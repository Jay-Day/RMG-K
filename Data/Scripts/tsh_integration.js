// Smash 64 — Tournament Stream Helper (TSH) Integration
//
// Sends player state (character, skin) and stage to TSH's web server.
// Communicates with http://localhost:5000/scoreboard1-*
// Assumes scoreboard 1.
//
// Configuration:
const CONFIG = {
  SERVER_URL: "http://localhost:5500",
  SCOREBOARD: 1,
  // Map port numbers to team-player coordinates: port 1 -> team 1, player 1, etc.
  PORT_MAPPING: {
    1: { team: 1, player: 1 },
    2: { team: 2, player: 1 },
    3: { team: 1, player: 2 },
    4: { team: 2, player: 2 },
  },
  UPDATE_INTERVAL: 60, // frames between updates (60 = ~1 second at 60fps)
};

// Screen IDs (Global.current_screen @ 0x800A4AD0)
const SCREENS = {
  VS_CSS: 0x10,
  CSS_1P: 0x11,
  TRAINING_CSS: 0x12,
  BONUS_1_CSS: 0x13,
  BONUS_2_CSS: 0x14,
  STAGE_SELECT: 0x15,
  VS_BATTLE: 0x16,
  RESULTS: 0x18,
  TRAINING: 0x36,
  REMIX_MODES: 0x77,
};

const CSS_SCREENS = new Set([
  SCREENS.VS_CSS,
  SCREENS.CSS_1P,
  SCREENS.TRAINING_CSS,
  SCREENS.BONUS_1_CSS,
  SCREENS.BONUS_2_CSS,
  SCREENS.STAGE_SELECT,
]);

const BATTLE_SCREENS = new Set([
  SCREENS.VS_BATTLE,
  SCREENS.RESULTS,
  SCREENS.TRAINING,
  SCREENS.REMIX_MODES,
]);

const CURRENT_SCREEN_ADDR = 0x800a4ad0; // Global.current_screen
// Global.match_info: the running mode's battle state. Training and Remix's
// modes have their own, so the VS one would give the last VS stage there.
const MATCH_INFO_PTR_ADDR = 0x800a50e8;
const OFF_STAGE_ID = 0x01; // byte

// TSH codenames are the in-game names, lowercased and joined with underscores.
// Names are read from RAM, as custom builds assign their own IDs; the tables
// below by ID are the fallback for ROMs without Remix's name tables.
const CHARACTER_CODENAMES = {
  0: "mario",
  1: "fox",
  2: "donkey_kong",
  3: "samus",
  4: "luigi",
  5: "link",
  6: "yoshi",
  7: "captain_falcon",
  8: "kirby",
  9: "pikachu",
  10: "jigglypuff",
  11: "ness",
  // 12: boss — no codename
  13: "metal_mario",
  // 14–25: polygon/NPC characters — no codename
  26: "giant_dk",
  27: "random",
  // 28: none — no codename
  29: "falco",
  30: "ganondorf",
  31: "young_link",
  32: "dr_mario",
  33: "wario",
  34: "dark_samus",
  35: "link",
  36: "samus",
  37: "ness",
  38: "lucas",
  39: "link",
  40: "captain_falcon",
  41: "fox",
  42: "mario",
  43: "luigi",
  44: "donkey_kong",
  45: "pikachu",
  46: "jigglypuff",
  47: "jigglypuff",
  48: "kirby",
  49: "yoshi",
  50: "pikachu",
  51: "samus",
  52: "bowser",
  53: "giga_bowser",
  54: "mad_piano",
  55: "wolf",
  56: "conker",
  57: "mewtwo",
  58: "marth",
  59: "sonic",
  // 60: sandbag — no codename
  61: "super_sonic",
  62: "sheik",
  63: "marina",
  64: "dedede",
  65: "goemon",
  66: "peppy",
  67: "slippy",
  68: "banjo_and_kazooie",
  69: "metal_luigi",
  70: "ebisumaru",
  71: "dragon_king",
  72: "crash",
  73: "peach",
  74: "roy",
  75: "dr_luigi",
  76: "lanky_kong",
};

// Regional and alternate names for a character TSH lists once.
const NAME_ALIASES = {
  DK: "Donkey Kong",
  Falcon: "Captain Falcon",
  "C. Falcon": "Captain Falcon", // Remix 1.4.1 and older
  Purin: "Jigglypuff",
  Pummeluff: "Jigglypuff",
};

function toCodename(name) {
  return name
    .toLowerCase()
    .replace(/[~\x7f]/g, " omega ") // Remix builds its "~" as byte 0x7F
    .replace(/&/g, " and ")
    .replace(/['.]/g, "")
    .replace(/[^a-z0-9]+/g, "_")
    .replace(/^_|_$/g, "");
}

// null for characters that aren't playable picks, so nothing is sent for them
function characterCodename(name) {
  if (name === "Sandbag" || name.startsWith("Poly ")) return null;
  const base = name.replace(/^[JE] /, ""); // regional variants
  return toCodename(NAME_ALIASES[base] || base);
}

// Remix's training menu has two parallel lists: entry_id_to_char_id (bytes)
// and string_table_char (name pointers). Its stage names are another list of
// pointers, indexed by stage ID. The addresses change between builds, so
// search the expansion pak for them, a chunk per frame to stay within the
// callback time limit.
const SCAN_START = 0x80400000;
const SCAN_END = 0x80800000;
const SCAN_CHUNK = 0x4000; // well under the callback time limit
const SCAN_RETRY_FRAMES = 300;
const SCAN_MAX_PASSES = 5; // then assume the ROM has no tables

let scanAddr = SCAN_START;
let scanWait = 0;
let scanPasses = 0;
let scanDone = false; // at least one full pass, or tables found
let idTableAddr = 0;
let nameTableAddr = 0;
let stageTableAddr = 0;
let romCodenames = null; // charId -> codename, null until tables are found

function readString(addr) {
  let str = "";
  for (let i = 0; i < 32; i++) {
    const c = memory.read8(addr + i);
    if (c === 0) break;
    str += String.fromCharCode(c);
  }
  return str;
}

function isRamPointer(value) {
  return value >= SCAN_START && value < SCAN_END;
}

function isNameTable(addr) {
  const first = memory.read32(addr);
  if (!isRamPointer(first)) return false;
  // "Mario", "Fox", "Donkey Kong" are stored back to back
  if (memory.read32(addr + 4) - first !== 6) return false;
  if (memory.read32(addr + 8) - first !== 10) return false;
  if (readString(first) !== "Mario") return false;
  // other tables start the same way, but only this one has Kirby 9th
  const ninth = memory.read32(addr + 8 * 4);
  return isRamPointer(ninth) && readString(ninth) === "Kirby";
}

function isStageTable(addr) {
  const first = memory.read32(addr);
  if (!isRamPointer(first)) return false;
  // the names are stored back to back, each padded to 4 bytes
  if (memory.read32(addr + 4) - first !== 16) return false;
  if (memory.read32(addr + 8) - first !== 28) return false;
  if (readString(first) !== "Peach's Castle") return false;
  const final = memory.read32(addr + 0x10 * 4);
  return isRamPointer(final) && readString(final) === "Final Destination";
}

function isIdTable(addr) {
  return (
    memory.read32(addr) === 0x00010203 &&
    memory.read32(addr + 4) === 0x04050607 &&
    memory.read32(addr + 8) === 0x08090a0b &&
    memory.read32(addr + 12) === 0x1d1e1f20
  );
}

function readCodenames() {
  const codenames = {};
  for (let entry = 0; entry < 256; entry++) {
    const ptr = memory.read32(nameTableAddr + entry * 4);
    if (!isRamPointer(ptr)) break;
    const name = readString(ptr);
    codenames[memory.read8(idTableAddr + entry)] = characterCodename(name);
    if (name === "Random") break; // always the last entry
  }
  return codenames;
}

function resetScan() {
  romCodenames = null;
  idTableAddr = nameTableAddr = stageTableAddr = 0;
  scanAddr = SCAN_START;
}

function scanForNameTables() {
  // another ROM may have been loaded since the tables were found
  if (romCodenames) {
    if (
      isIdTable(idTableAddr) &&
      isNameTable(nameTableAddr) &&
      (!stageTableAddr || isStageTable(stageTableAddr))
    )
      return;
    resetScan();
    scanWait = 0;
    scanPasses = 0;
    scanDone = false;
  }

  if (scanPasses >= SCAN_MAX_PASSES) return;

  if (scanWait > 0) {
    scanWait--;
    return;
  }

  const end = Math.min(scanAddr + SCAN_CHUNK, SCAN_END);
  for (; scanAddr < end; scanAddr += 4) {
    const word = memory.read32(scanAddr);
    if (word === 0x00010203) {
      if (isIdTable(scanAddr)) idTableAddr = scanAddr;
    } else if (word >>> 22 === 0x201) {
      // 0x80400000-0x807fffff
      if (!nameTableAddr && isNameTable(scanAddr)) nameTableAddr = scanAddr;
      if (!stageTableAddr && isStageTable(scanAddr)) stageTableAddr = scanAddr;
    }
  }

  const passDone = scanAddr >= SCAN_END;
  if (idTableAddr && nameTableAddr && (stageTableAddr || passDone)) {
    romCodenames = readCodenames();
    scanDone = true;
    print(
      "[TSH] Read " + Object.keys(romCodenames).length + " character names from ROM",
    );
  } else if (passDone) {
    // not loaded yet, or not a Remix ROM
    scanDone = true;
    scanPasses++;
    scanWait = SCAN_RETRY_FRAMES;
    resetScan();
  }
}

// Stage ID -> TSH codename for the original game's stages
const VANILLA_STAGES = {
  0x00: "peachs_castle",
  0x01: "sector_z",
  0x02: "congo_jungle",
  0x03: "planet_zebes",
  0x04: "hyrule_castle",
  0x05: "yoshis_island",
  0x06: "dream_land",
  0x07: "saffron_city",
  0x08: "mushroom_kingdom",
  0x09: "dream_land_beta_1",
  0x0a: "dream_land_beta_2",
  0x0b: "how_to_play",
  0x0c: "mini_yoshis_island",
  0x0d: "meta_crystal",
  0x0e: "duel_zone",
  0x10: "final_destination",
};

const RACE_TO_THE_FINISH = 0x0f; // its entry holds a placeholder name

// Player struct node layout (Global.p_struct_head linked list, exists during battle)
const P_STRUCT_HEAD = 0x80130d84;
const OFF_NEXT = 0x00;
const OFF_OBJ = 0x04;
const OFF_SKIN = 0x10;
const OFF_ID = 0x08;
const OFF_DMG = 0x2c;

// CSS player struct layout (CharacterSelect.asm)
const CSS_OFF_CHAR_ID = 0x48; // word — selected character ID
const CSS_OFF_COSTUME = 0x4c; // word — selected costume index
const CSS_OFF_TYPE = 0x84; // word — panel state: 0=human, 1=CPU, 2=closed

// Per-screen CSS struct base addresses and strides (CharacterSelect.asm constants)
const CSS_STRUCTS = {
  [SCREENS.VS_CSS]: { base: 0x8013ba88, stride: 0xbc },
  [SCREENS.CSS_1P]: { base: 0x80138ec0, stride: 0xb8 },
  [SCREENS.TRAINING_CSS]: { base: 0x80138558, stride: 0xb8 },
  [SCREENS.BONUS_1_CSS]: { base: 0x80137620, stride: 0xb8 },
  [SCREENS.BONUS_2_CSS]: { base: 0x80137620, stride: 0xb8 },
};

let frameCount = 0;
let prevInBattle = false;

function getCharacterCodename(charId) {
  if (romCodenames) return romCodenames[charId] || null;
  // don't guess by ID while the first search is still running
  return scanDone ? CHARACTER_CODENAMES[charId] || null : null;
}

function getStageName(stageId) {
  if (stageId === RACE_TO_THE_FINISH) return null;
  if (!stageTableAddr || !romCodenames) return VANILLA_STAGES[stageId] || null;
  const ptr = memory.read32(stageTableAddr + stageId * 4);
  if (!isRamPointer(ptr)) return null;
  const codename = toCodename(readString(ptr));
  // bonus stages aren't picks
  if (/^(break_the_targets|board_the_platforms)$/.test(codename)) return null;
  return codename || null;
}

// Updates are resent every interval, so only changes are logged
const lastLogged = {};

function logChange(key, value, message) {
  if (lastLogged[key] === value) return;
  lastLogged[key] = value;
  print("[TSH] Sending " + message);
}

function sendToTSH(team, player, codename, skin) {
  const who = "team " + team + " player " + player;
  logChange(who, codename + " " + skin, who + ": " + codename + ", skin " + skin);

  const endpoint =
    CONFIG.SERVER_URL +
    "/scoreboard" +
    CONFIG.SCOREBOARD +
    "-update-team-" +
    team +
    "-" +
    player;

  const payload = {
    mains: {
      ssb64: [[codename, String(skin)]],
    },
  };

  const options = {
    method: "POST",
    body: JSON.stringify(payload),
    headers: { "Content-Type": "application/json" },
  };

  fetchAsync(endpoint, options);
}

function sendStageToTSH(codename) {
  logChange("stage", codename, codename ? "stage: " + codename : "stage clear");

  const endpoint =
    CONFIG.SERVER_URL +
    "/scoreboard" +
    CONFIG.SCOREBOARD +
    "-set-current-stage";

  const options = {
    method: "POST",
    body: JSON.stringify({ codename: codename }),
    headers: { "Content-Type": "application/json" },
  };

  fetchAsync(endpoint, options);
}

print("[TSH] Script loaded");

// Winner detection via PC hook (if supported) or memory polling fallback
// v0 contains winner ID (0-3) at: 0x80131EB0 + 0x10C

const WINNER_PC_BASE = 0x80131eb0;
const WINNER_PC_OFFSET = 0x10c;

function reportWinner(winner) {
  print("[TSH] Winner: player " + (winner + 1));
  const port = winner + 1;
  const mapping = CONFIG.PORT_MAPPING[port];
  if (mapping) {
    const scoreupUrl =
      CONFIG.SERVER_URL +
      "/scoreboard" +
      CONFIG.SCOREBOARD +
      "-team" +
      mapping.team +
      "-scoreup";
    print("[TSH] Sending score up for team " + mapping.team);
    fetchAsync(scoreupUrl);
  }
}

let useOnPC = true;
try {
  emu.on_pc(WINNER_PC_BASE + WINNER_PC_OFFSET, () => {
    const screen = memory.read8(CURRENT_SCREEN_ADDR);
    if (!BATTLE_SCREENS.has(screen)) return;
    const winner = emu.getReg("v0") | 0;
    if (winner < 0 || winner > 3) return;
    reportWinner(winner);
  });
  print("[TSH] Using per-instruction PC hook");
} catch (e) {
  print("[TSH] PC hook not supported: " + e.toString());
  useOnPC = false;
}

if (!useOnPC) {
  const WINNER_FLAG_BASE = 0x80139bd0;
  const WINNER_CLEAR_BASE = 0x80139bb0;
  const RESULTS_KIND_ADDR = 0x80139c10;
  const RESULTS_KIND_NO_CONTEST = 4;
  const RESULTS_TICS_ADDR = 0x80139b78; // frames spent on the results screen

  let winnerReported = false;
  let prevScreen = 0;

  function getWinner() {
    for (let p = 0; p < 4; p++) {
      if (
        memory.read32(WINNER_FLAG_BASE + p * 4) === 1 &&
        memory.read32(WINNER_CLEAR_BASE + p * 4) === 0
      ) {
        return p;
      }
    }
    return -1;
  }

  emu.on_frame(() => {
    const screen = memory.read8(CURRENT_SCREEN_ADDR);
    if (screen !== SCREENS.RESULTS) {
      if (prevScreen === SCREENS.RESULTS) winnerReported = false;
      prevScreen = screen;
      return;
    }
    prevScreen = screen;

    if (winnerReported) return;

    // until the results screen has set up, this memory holds leftovers
    const tics = memory.read32(RESULTS_TICS_ADDR);
    if (tics < 10 || tics > 120) return;
    // No Contest puts everyone in first place
    if (memory.read32(RESULTS_KIND_ADDR) === RESULTS_KIND_NO_CONTEST) return;

    const w = getWinner();
    if (w < 0) return;

    winnerReported = true;
    reportWinner(w);
  });
  print("[TSH] Using memory polling fallback");
}

// Character/skin + stage updates
emu.on_frame(() => {
  frameCount++;
  scanForNameTables();

  const screen = memory.read8(CURRENT_SCREEN_ADDR);
  const inBattle = BATTLE_SCREENS.has(screen);

  if (prevInBattle && !inBattle) sendStageToTSH("");
  prevInBattle = inBattle;

  if (frameCount % CONFIG.UPDATE_INTERVAL !== 0) return;

  if (inBattle) {
    // Send stage every interval (not just on change)
    const matchInfo = memory.read32(MATCH_INFO_PTR_ADDR);
    const stageName = matchInfo
      ? getStageName(memory.read8(matchInfo + OFF_STAGE_ID))
      : null;
    if (stageName) sendStageToTSH(stageName);
    // Read characters from in-battle player struct linked list
    let nodeAddr = memory.read32(P_STRUCT_HEAD);
    let port = 1;

    while (nodeAddr !== 0) {
      const nextAddr = memory.read32(nodeAddr + OFF_NEXT);
      const objAddr = memory.read32(nodeAddr + OFF_OBJ);

      if (objAddr !== 0) {
        const charId = memory.read32(nodeAddr + OFF_ID);
        const skin = memory.read8(nodeAddr + OFF_SKIN);
        const codename = getCharacterCodename(charId);

        const mapping = CONFIG.PORT_MAPPING[port];
        if (mapping && codename) {
          sendToTSH(mapping.team, mapping.player, codename, skin);
        }
      }

      port++;
      nodeAddr = nextAddr;
    }
  } else if (CSS_SCREENS.has(screen)) {
    const css = CSS_STRUCTS[screen];
    if (css) {
      for (let port = 1; port <= 4; port++) {
        const base = css.base + (port - 1) * css.stride;
        const type = memory.read32(base + CSS_OFF_TYPE);
        if (type === 2) continue; // closed slot

        const charId = memory.read32(base + CSS_OFF_CHAR_ID);
        const costume = memory.read32(base + CSS_OFF_COSTUME) & 0xff;
        const codename = getCharacterCodename(charId);
        const mapping = CONFIG.PORT_MAPPING[port];
        if (mapping && codename) {
          sendToTSH(mapping.team, mapping.player, codename, costume);
        }
      }
    }
  }
});
