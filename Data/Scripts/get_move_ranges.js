// Super Smash Bros. move hitbox range recorder
// Use in training mode, always facing right.
//
// Action string tables are auto-detected from Training.update_actions_ in RDRAM.
var CURRENT_SCREEN_ADDR = 0x800a4ad0; // Global.current_screen (u8)
var TRAINING_MODE_SCREEN = 0x36; // Global.screen.TRAINING_MODE

var characterActionStringTable = 0; // Character.action_string.table
var sharedStringTable = 0; // Action.shared_action_string_table
var warnedNotInTraining = false;
var tableScanFailedLogged = false;

console.log("get_move_ranges: started");

function decodeLi(lui, loIns) {
  var hi = (lui & 0xffff) << 16;
  var lo = loIns & 0xffff;
  if (loIns >>> 26 === 0x09 && lo & 0x8000) lo -= 0x10000; // addiu sign-extend
  return (hi + lo) >>> 0;
}

function decodeJumpTarget(ins) {
  var op = ins >>> 26;
  if (op !== 0x02 && op !== 0x03) return 0; // j / jal
  return (0x80000000 | ((ins & 0x03ffffff) << 2)) >>> 0;
}

function findActionStringTables() {
  // Fixed hook in Training Mode overlay (Training.run_after_object_routines_)
  var hook = decodeJumpTarget(memory.read32(0x8018da50));
  if (!hook) return null;

  // First instruction of run_after_object_routines_ is `jal update_actions_`
  var updateActions = decodeJumpTarget(memory.read32(hook));
  if (!updateActions) return null;

  // Scan inside Training.update_actions_ (~512 bytes) for the unique table lookup
  for (var addr = updateActions; addr < updateActions + 0x200; addr += 4) {
    if (memory.read32(addr) !== 0x2d8100dc) continue; // sltiu at, t4, 0x00DC
    if (memory.read32(addr + 0x04) >>> 16 !== 0x5020) continue; // beqzl at, _unique
    if (memory.read32(addr + 0x08) !== 0x8d0d0008) continue; // lw t5, 0x0008(t0)

    return {
      shared: decodeLi(memory.read32(addr + 0x0c), memory.read32(addr + 0x10)),
      character: decodeLi(
        memory.read32(addr + 0x24),
        memory.read32(addr + 0x28),
      ),
    };
  }
  return null;
}

function ensureActionStringTables() {
  if (characterActionStringTable && sharedStringTable) return true;
  var tables = findActionStringTables();
  if (!tables) {
    if (!tableScanFailedLogged) {
      console.log("get_move_ranges: waiting for Training.update_actions_ to load in RDRAM...");
      tableScanFailedLogged = true;
    }
    return false;
  }
  sharedStringTable = tables.shared;
  characterActionStringTable = tables.character;
  console.log(
    "get_move_ranges: detected sharedStringTable=0x" +
      sharedStringTable.toString(16) +
      ", characterActionStringTable=0x" +
      characterActionStringTable.toString(16),
  );
  return true;
}

function isInTrainingMode() {
  return memory.read8(CURRENT_SCREEN_ADDR) === TRAINING_MODE_SCREEN;
}

if (isInTrainingMode()) {
  ensureActionStringTables();
} else {
  console.log(
    "get_move_ranges: not in Training Mode — enter Training Mode to detect move string tables and record ranges.",
  );
  warnedNotInTraining = true;
}

var ranges = {};

var hitbox_offsets = [0x294, 0x358, 0x41c, 0x4e0];

var lastAction = -1;
var wasInHitlag = false;
var actionStartX = 0;
var actionStartY = 0;
var actionStartFacing = 1;
var frameStart = -1;
var frameEnd = -1;
var frameCounter = 1;
var minx = Infinity,
  maxx = -Infinity;
var miny = Infinity,
  maxy = -Infinity;
var relativeminx = Infinity,
  relativemaxx = -Infinity;
var relativeminy = Infinity,
  relativemaxy = -Infinity;

// Clears the extents collected for the current action
function resetRanges() {
  minx = Infinity;
  maxx = -Infinity;
  miny = Infinity;
  maxy = -Infinity;
  relativeminx = Infinity;
  relativemaxx = -Infinity;
  relativeminy = Infinity;
  relativemaxy = -Infinity;
}

function readString(addr) {
  var s = "";
  for (var i = 0; i < 256; i++) {
    var c = memory.read8(addr + i);
    if (c === 0) break;
    s += String.fromCharCode(c);
  }
  return s;
}

emu.on_frame(function () {
  if (!isInTrainingMode()) {
    if (!warnedNotInTraining) {
      console.log(
        "get_move_ranges: left Training Mode — enter Training Mode to continue recording.",
      );
      warnedNotInTraining = true;
    }
    lastAction = -1;
    resetRanges();
    return;
  }
  warnedNotInTraining = false;

  if (!ensureActionStringTables()) return;

  var pAddr = 0x800466fc;
  var pObject = memory.read32(pAddr);
  if (!pObject) return;
  var pStruct = memory.read32(pObject + 0x84);
  if (!pStruct) return;

  var action = memory.read32(pStruct + 0x24);
  var facing = (memory.read32(pStruct + 0x44) | 0) < 0 ? -1 : 1; // 1 = right, -1 = left
  var playerPos = memory.read32(pStruct + 0x78);
  var playerX = memory.readFloat(playerPos);
  var playerY = memory.readFloat(playerPos + 0x4);

  if (action !== lastAction) {
    // Resolve previous action's name
    var actionName = "0x" + lastAction.toString(16);

    if (lastAction !== -1 && ensureActionStringTables()) {
      if (lastAction < 0x00dc) {
        var ptr = memory.read32(sharedStringTable + (lastAction << 2));
        if (ptr) actionName = readString(ptr);
      } else {
        var charId = memory.read32(pStruct + 0x0008);
        var tablePos = memory.read32(
          characterActionStringTable + (charId << 2),
        );
        var strAddr = tablePos + ((lastAction - 0x00dc) << 2);
        if (strAddr) {
          try {
            var namePtr = memory.read32(strAddr);
            if (namePtr) actionName = readString(namePtr);
          } catch (e) {
            console.log("Error reading action name for " + actionName);
          }
        }
      }
    }

    // Log and record completed action if it had hitboxes
    if (maxx > -Infinity) {
      console.log(
        "== " +
          actionName +
          " (0x" +
          lastAction.toString(16) +
          ") ==" +
          "\nframeStart: " +
          frameStart +
          "\nframeEnd:   " +
          frameEnd +
          "\nabsolute:   " +
          [minx, maxx, miny, maxy].join(", ") +
          "\nrelative:   " +
          [relativeminx, relativemaxx, relativeminy, relativemaxy].join(", ") +
          "\n==========",
      );
      ranges[actionName] = {
        frameStart: frameStart,
        frameEnd: frameEnd,
        absolute: [minx, maxx, miny, maxy],
        relative: [relativeminx, relativemaxx, relativeminy, relativemaxy],
      };

      // Write updated JSON to file
      var f = std.open("ranges.txt", "wb");
      if (f) {
        f.puts(JSON.stringify(ranges, null, 2));
        f.close();
      }
    }

    resetRanges();
    lastAction = action;
    frameCounter = 1;
    frameStart = -1;
    frameEnd = -1;
    actionStartX = playerX;
    actionStartY = playerY;
    actionStartFacing = facing;
    wasInHitlag = false;
  }

  // Count the first hitlag frame (the actual hit frame), skip subsequent frozen frames
  var inHitlag = (memory.read32(pStruct + 0x40) | 0) > 0;
  if (inHitlag && wasInHitlag) return;
  wasInHitlag = inHitlag;

  // Accumulate hitbox extents for all 4 hitbox slots
  for (var j = 0; j < 4; j++) {
    var hb = pStruct + hitbox_offsets[j];
    var active = memory.read32(hb);
    if (!active) continue;

    if (frameStart === -1) frameStart = frameCounter;
    frameEnd = frameCounter;

    var x = memory.readFloat(hb + 0x44);
    var y = memory.readFloat(hb + 0x48);
    var size = memory.readFloat(hb + 0x24);
    var r = size / 2.0;

    // Normalize X offsets as if facing right (flip sign when facing left)
    var relX = (x - playerX) * facing;
    relativemaxx = Math.max(relX + r, relativemaxx).toFixed(0);
    relativeminx = Math.min(relX - r, relativeminx).toFixed(0);
    relativemaxy = Math.max(y + r - playerY, relativemaxy).toFixed(0);
    relativeminy = Math.min(y - r - playerY, relativeminy).toFixed(0);

    var rx = (x - actionStartX) * actionStartFacing;
    var ry = y - actionStartY;
    maxx = Math.max(rx + r, maxx).toFixed(0);
    minx = Math.min(rx - r, minx).toFixed(0);
    maxy = Math.max(ry + r, maxy).toFixed(0);
    miny = Math.min(ry - r, miny).toFixed(0);
  }

  frameCounter += 1;
});
