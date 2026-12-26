// Smash Remix 2.0.1: "stage-list" game option (Stage list), the part that
// is the same for every list
//
// The host picks a list of up to 85 stages (one of the pack's preset lists,
// a saved one or their own), each with its own hazard mode.
// The stage select screen then shows only those stages (Remix's tournament
// table: up to 5 pages of 18 cells, R/Z switch pages), Random and a match
// with stage select off pick only among them, and every stage is played with
// the hazard mode the host chose for it. This file holds the fixed edits, the
// option's `patches` in the pack. The client makes the list part (L1-L5) from
// the pack's `stageList` block and the host's list
// (Source/RMG-Core/StageList.cpp; the README's "Stage lists" says what goes
// where). To check a list by hand, write stage-list-entries.asm with its
// tables as `origin`/`db` lines and assemble over a copy of the ROM:
//   bass.exe -o patched.z64 smash-remix-2.0.1-stage-list.asm
// then compare patched.z64 with the ROM the match's patches make.
//
// Why the tournament layout: it is Remix's own stage table that holds any
// stage ids page by page, has no C-down layout variants (a variant is a
// stage id of its own, so it can be a list entry) and no L hazard toggle.
// Hovering a stage, or Random's pick, sets the hazard mode from
// Stages.tournament_hazard_mode_table, one byte per stage id; the list part
// writes the chosen modes there. So a stage can be in the list once.
//
// The grid. A list has one grid size, columns x rows from 1x1 to 6x3, the
// same on every page. A page keeps its 18-byte stride in the table and uses
// its first columns * rows cells, row by row. A cell holds a stage id,
// Random's id (0xDE) or BLANK (0xFF, no stage uses it). The stages of a row
// are one run with no blank between them, anywhere in the row; a page can
// have whole blank rows but always has a stage. Blank cells are not drawn and
// the cursor never stops on them. The icons are drawn at the scale and
// positions in the grid block (L4, see GRID below), which the client makes
// from the grid size: Remix draws its 6x3 grid of 40x30 icons at x = 30,
// y = 20 on a 42x32 pitch, so a smaller grid's icons are scaled up within
// that 250x94 area (at most 80 wide with one row, 48 with two, 40 with
// three), centred. The cursor is scaled and placed with them. Each page is
// then moved as a whole so that its stages (Random's cell included) sit
// centred in the grid: by half a column for each column it leaves free on one
// side more than on the other, and by half a row for each row it leaves free
// (the page shift table, L5, see SHIFT below). A page that fills the grid
// doesn't move.
//
// Stick movement (G4): left/right go to the next stage of the row and wrap
// within the row's run; up/down go to the next row up/down that has a stage,
// wrapping top/bottom and skipping blank rows, at the column closest to the
// cursor's. A move that ends where it started does nothing (no sound). On
// entering the screen and after R/Z, a cursor on a blank cell or outside the
// grid moves to the closest stage of its row, or when the row has none, of
// the first row that has one (G5). The Random roulette picks among the
// page's stages, uniformly, and stops if the page has none (G7).
//
// Nothing here depends on save data: a Remix save restores the Stage Select
// Layout, Hazard Mode and random stage toggles, but the Stages code below no
// longer reads the layout toggle, Random's list no longer comes from the
// toggles, and the hazard mode is overwritten on every hover and Random pick.
//
// Remix code and data are at RAM 0x80400000, copied unchanged from ROM
// 0x02C00000 at boot (rom = ram - 0x7D800000). The stage select overlay
// (scene 0x15) is loaded from ROM 0x14D670 to RAM 0x80131B00 each time the
// screen starts (rom = ram - 0x7FFE4490).
//
// ROM: Smash_Remix_2.0.1.z64, MD5 2B2D6B295106C54216B7FC7A2F14346E.

arch n64.cpu
endian msb

constant r0(0)
constant at(1)
constant v0(2)
constant v1(3)
constant a0(4)
constant a1(5)
constant a2(6)
constant a3(7)
constant t0(8)
constant t1(9)
constant t2(10)
constant t3(11)
constant t4(12)
constant t5(13)
constant t6(14)
constant t7(15)
constant t8(24)
constant t9(25)
constant s7(23)
constant sp(29)
constant ra(31)
constant f0(0)
constant f2(2)
constant f4(4)
constant f6(6)
constant f8(8)
constant f10(10)

macro seek(variable ram) {
    origin ram - 0x80400000 + 0x02C00000
    base ram
}
macro seek_sss(variable ram) {
    origin ram - 0x7FFE4490
    base ram
}

// Remix RAM used below (all in 0x8045xxxx, addressed from t0/t4/t9 = 0x80450000)
constant ROW(0x7000)                        // Stages.row (byte)
constant COLUMN(0x7001)                     // Stages.column (byte)
constant ORIGINAL_ID(0x7002)                // Stages.original_stage_id (byte)
constant PAGE(0x7004)                       // Stages.page_number (word)
constant ROULETTE_TIMER(0x700C)             // Stages.roulette_cursor_timer
constant ROULETTE_B(0x7010)                 // Stages.roulette_pressed_b
constant PAGES(0x6704)                      // Stages.stage_table_pages[TOURNAMENT]
constant IMAGES(0x6710)                     // Stages.image_table (5 pages x 18 words)
constant IMAGES_POINTER(0x6878)             // Stages.image_table_pointer
constant TABLE(0x68E0)                      // Stages.stage_table_tournament (5 pages x 18 bytes)
constant RANDOM(0xDE)                       // Stages.id.RANDOM
constant BLANK(0xFF)                        // a cell without a stage
constant IMAGE_TO_CELL(TABLE - IMAGES / 4)  // (image entry & 0xFFFF) / 4 + this = its cell

// Stage select overlay addresses
constant SLOT(0x80134BD8)                   // sMNMapsCursorSlot, spoofed as Remix does
constant RETURN_RIGHT(0x80134210)           // where the overlay goes on after right/left/down/up
constant RETURN_LEFT(0x8013410C)
constant RETURN_DOWN(0x8013403C)
constant RETURN_UP(0x80133F68)
constant RETURN_NONE(0x801342F4)            // the input routine's end

// GRID: the per-list grid block (L4, 15 words, written by the client).
//   +0x00 byte  columns (1-6)
//   +0x01 byte  rows (1-3)
//   +0x02 byte  cells = columns * rows
//   +0x03 byte  0
//   +0x04 half  icon image flags: 0x0220 at scale 1 (fast copy, as Remix),
//               0x0200 when scaled (fast copy can't scale)
//   +0x06 half  0
//   +0x08 float icon scale (x and y)
//   +0x0C float cursor scale (Remix: 0.84375 at icon scale 1)
//   +0x10 float cursor x - icon x (Remix: -6 at icon scale 1)
//   +0x14 float cursor y - icon y (Remix: -6)
//   +0x18 float[6] icon x of each column
//   +0x30 float[3] icon y of each row
// It sits where Remix's get_index_ and check_valid_page_ were (G1).
constant GRID(0x80454864)
constant GRID_COLUMNS(0x4864)
constant GRID_ROWS(0x4865)
constant GRID_CELLS(0x4866)
constant GRID_FLAGS(0x4868)
constant GRID_ICON_SCALE(0x486C)
constant GRID_CURSOR_SCALE(0x4870)
constant GRID_CURSOR_DX(0x4874)
constant GRID_CURSOR_DY(0x4878)
constant GRID_X(0x487C)
constant GRID_Y(0x4894)
constant GRID_END(0x804548A0)

// SHIFT: the page shift table (L5, 10 words, written by the client): how far
// each page's icons and cursor move, in pixels, as floats.
//   +0x00 float[5] x shift of each page (right positive)
//   +0x14 float[5] y shift of each page (down positive)
// It sits in right_check_'s L hazard toggle code (G14).
constant SHIFT(0x80454FE4)
constant SHIFT_X(0x4FE4)
constant SHIFT_Y(0x4FF8)
constant SHIFT_END(0x8045500C)

// ---------------------------------------------------------------------------
// F1. Toggles.entry_sss_layout value word: TOURNAMENT at boot, so Remix's
// settings menu shows the layout in use when no save is loaded.
seek(0x80466ED4)
    dw 1                                    // was: 0 (NORMAL)

// ---------------------------------------------------------------------------
// F2. Every read of the Stage Select Layout toggle in Stages.asm reads
// TOURNAMENT (each follows `li rX, Toggles.entry_sss_layout`). A loaded save
// or the settings menu can still change the toggle; the stage select ignores it.
// (The reads in check_valid_page_ and get_stage_id_ go with G1 and G2.)
seek(0x804547C4); ori t1, r0, 1             // update_stage_icons_   was: lw t1, 0x0004(t1)
seek(0x80454BCC); ori t3, r0, 1             // update_text_ hazard   was: lw t3, 0x0004(t3)
seek(0x80454CF0); ori t0, r0, 1             // update_text_ layout   was: lw t0, 0x0004(t0)
seek(0x80454D50); ori t3, r0, 1             // update_text_ cursor   was: lw t3, 0x0004(t3)
seek(0x80454EC0); ori t1, r0, 1             // right_check_ pages    was: lw t1, 0x0004(t1)
seek(0x80454FD8); ori t0, r0, 1             // right_check_ L toggle was: lw t0, 0x0004(t0)
seek(0x804550DC); ori t1, r0, 1             // right_check_ C-down   was: lw t1, 0x0004(t1)
seek(0x804562D4); ori t1, r0, 1             // setup_ hazard labels  was: lw t1, 0x0004(t1)
seek(0x804565D0); ori t1, r0, 1             // setup_ L button       was: lw t1, 0x0004(t1)
seek(0x8045EADC); ori at, r0, 1             // swap_stage_ Random    was: lw at, 0x0004(at)

// ---------------------------------------------------------------------------
// F4. Stages.add_stage_to_random_list_: Stages.swap_stage_ calls it once per
// stage that has a random toggle (a0 = toggle entry, a1 = stage id, a2 =
// TRUE to add regardless). Remix adds the stage when its toggle is on and,
// on the tournament layout, its Tournament profile default is on. Add it
// when it is on the stage select's table instead (Random and blank cells
// never match a stage id). Returns v0 = added and v1 = random_count like
// Remix's routine.
seek(0x804556B8)
    addiu   sp, sp, -0x0010
    sw      t0, 0x0004(sp)
    sw      t1, 0x0008(sp)
    sw      t2, 0x000C(sp)
    lui     t1, 0x8045
    lw      v1, 0x5818(t1)                  // v1 = Stages.random_count (0x80455818)
    bnez    a2, _add                        // Remix's fallback: add every stage
    ori     v0, r0, 0                       // v0 = FALSE
    lui     t0, 0x8045
    ori     t0, t0, 0x68E0                  // t0 = Stages.stage_table_tournament
    addiu   t2, t0, 90                      // t2 = end of its 5 pages
_loop:
    lbu     v0, 0x0000(t0)                  // v0 = stage id of this icon
    beq     v0, a1, _add                    // the stage is on the stage select
    addiu   t0, t0, 0x0001
    bne     t0, t2, _loop
    nop
    b       _end
    ori     v0, r0, 0                       // v0 = FALSE
_add:
    addiu   v1, v1, 0x0001                  // v1 = random_count + 1
    sw      v1, 0x5818(t1)                  // update random_count
    addu    t0, t1, v1
    sb      a1, 0x5757(t0)                  // Stages.random_table[random_count - 1] = stage id
    ori     v0, r0, 1                       // v0 = TRUE
_end:
    lw      t0, 0x0004(sp)
    lw      t1, 0x0008(sp)
    lw      t2, 0x000C(sp)
    jr      ra
    addiu   sp, sp, 0x0010

// page_shift_: adds the current page's shift (SHIFT) to an icon's or the
// cursor's position: f4 = x, f8 = y. Called from G10 and G11. It sits in
// Remix's always-loaded code, like G10, so G10 never calls into an overlay.
// Changes t6, t7 and f6.
page_shift_:
    lui     t6, 0x8045
    lw      t7, PAGE(t6)
    sll     t7, t7, 2
    addu    t7, t7, t6
    lwc1    f6, SHIFT_X(t7)
    add.s   f4, f4, f6
    lwc1    f6, SHIFT_Y(t7)
    jr      ra
    add.s   f8, f8, f6
    if pc() > 0x80455758 {
        error "F4 + page_shift_ too long"
    }
    while pc() < 0x80455758 {               // rest of the old body (up to Stages.random_table)
        nop
    }

// ---------------------------------------------------------------------------
// F5. Stages.swap_stage_ (Stages.asm ~5416): after Random picks a stage on the
// tournament layout and sets its hazard mode, Remix branches to the end and
// skips setting Stages.dont_freeze_stage for the picked stage, so "movement
// off" followed whatever stage the cursor was on before Random. Fall through
// to that code instead.
seek(0x8045EB04)
    nop                                     // was: b _end (0x1000000C)

// ---------------------------------------------------------------------------
// G1. Remix's get_index_ and check_valid_page_ (0x80454864-0x8045492F) had
// get_stage_id_ as their only caller; G2 does their work inline. Their space
// holds the grid block and G5. The block's default here is Remix's own 6x3
// grid, so a list part without a grid block (L4) still gets a 6x3 grid;
// L4, assembled after this, writes over it.
seek(GRID)
    db 6, 3, 18, 0
    dh 0x0220, 0
    float32 1.0, 0.84375, -6.0, -6.0
    float32 30.0, 72.0, 114.0, 156.0, 198.0, 240.0
    float32 20.0, 52.0, 84.0
    if pc() != GRID_END {
        error "grid block size"
    }

// G5. grid_validate_: puts a cursor that is outside the grid or on a blank
// cell on the closest stage of its row, or when the row has none, on the
// closest stage of the first row (from the top) that has one. Also puts an
// out-of-range page back to the first page, as get_stage_id_ does. Called from
// the overlay's mnMapsInitVars (G9), before the screen's name, cursor and
// preview are made, and after R/Z change the page (G8). Changes at, a0-a3,
// v0, v1 and t2-t9; returns t0 = 0x80450000, t1 = page and t7 = the byte at
// 0x800A4937 (the overlay line the call replaced).
grid_validate_:
    or      t8, ra, r0                      // t8 = return address
    lui     t0, 0x8045
    lw      t1, PAGE(t0)
    lw      t2, PAGES(t0)
    sltu    t2, t1, t2
    bnez    t2, _v_page_ok
    ori     t2, t0, IMAGES                  // (delay) t2 = Stages.image_table
    sw      r0, PAGE(t0)                    // page out of range: first page
    sw      t2, IMAGES_POINTER(t0)
_v_page_ok:
    jal     grid_page_                      // t0 = 0x80450000, t5 = columns, a3 = page's first cell
    nop
    lbu     t1, GRID_ROWS(t0)               // t1 = rows
    lbu     a1, ROW(t0)                     // a1 = row
    lbu     t3, COLUMN(t0)                  // t3 = column
    sltu    at, a1, t1
    beqz    at, _from_top                   // row outside the grid
    or      a0, a1, r0
    jal     grid_run_                       // v0/v1 = first/last stage column of the row
    nop
    slt     at, v1, v0
    beqz    at, _clamp                      // the row has a stage
    or      t9, t3, r0                      // (delay) t9 = column
_from_top:
    addiu   a1, t1, -1                      // so that the search starts at row 0
    jal     grid_find_row_                  // a1 = first row with a stage, t9 = its closest column
    ori     t4, r0, 1                       // (delay) step: one row down
_clamp:
    jal     grid_clamp_                     // t9 = the closest stage column of the row
    nop
    sb      a1, ROW(t0)
    sb      t9, COLUMN(t0)
    lw      t1, PAGE(t0)                    // t1 = page (for G8's caller)
    lui     t7, 0x800A
    jr      t8
    lbu     t7, 0x4937(t7)                  // t7 = the line G9 replaced
    if pc() > 0x80454930 {
        error "G5 too long"
    }
    while pc() < 0x80454930 {
        nop
    }

// ---------------------------------------------------------------------------
// G2. Stages.get_stage_id_ from its first call (Stages.asm ~1456): Remix
// called check_valid_page_ and get_index_ and read the stage id at
// page * 18 + row * 6 + column. Do the page check inline and use the grid's
// column count. A blank cell reads as Random (the cursor never stops on one;
// this only keeps any other caller safe). Then, as F3 did before, skip
// Remix's per-page hazard exceptions for three stages its own tournament
// table lists twice; the table decides for every stage. get_stage_id_ saved
// t0-t3 and ra.
seek(0x80454948)
    lui     t0, 0x8045
    lw      t1, PAGE(t0)                    // t1 = page
    lw      t2, PAGES(t0)                   // t2 = page count
    sltu    t2, t1, t2
    bnez    t2, _page_ok
    ori     t2, t0, IMAGES                  // (delay) t2 = Stages.image_table
    or      t1, r0, r0                      // page out of range: first page
    sw      r0, PAGE(t0)
    sw      t2, IMAGES_POINTER(t0)
_page_ok:
    sll     t2, t1, 4
    sll     t1, t1, 1
    addu    t1, t1, t2                      // t1 = page * 18
    lbu     t2, ROW(t0)
    lbu     t3, GRID_COLUMNS(t0)
    multu   t2, t3
    lbu     t3, COLUMN(t0)
    addu    t1, t1, t3
    mflo    t2
    addu    t1, t1, t2                      // t1 = page * 18 + row * columns + column
    addu    t1, t1, t0
    lbu     v0, TABLE(t1)                   // v0 = stage id
    sltiu   t1, v0, RANDOM + 1
    bnez    t1, _id_ok
    nop
    ori     v0, r0, RANDOM                  // blank: Random
_id_ok:
    sb      v0, ORIGINAL_ID(t0)             // Stages.original_stage_id
    ori     t0, r0, RANDOM
    beq     t0, v0, 0x80454A6C              // Random: _end (no hazard mode, no variant)
    nop
    b       0x80454A10                      // the hazard mode from Stages.tournament_hazard_mode_table
    nop

// G12. One page: no page row. Stages.setup_ draws the page row in two runs:
// the left arrow, "Page", the page number and the right arrow
// (0x8045607C-0x804561BF, before the stage name) and the R and Z button
// images (0x80456208-0x804562B7, before the display order write). With one
// page (Stages.stage_table_pages[TOURNAMENT] = 1) both runs are skipped;
// everything else in setup_ runs as before. Each run's first instruction
// (ori a0, r0, 4) jumps here and is done here; its delay slot is the run's
// own second instruction. Nothing else draws or updates these objects.
page_row_:
    lui     at, 0x8045
    lw      at, PAGES(at)
    sltiu   at, at, 2
    beqz    at, 0x80456084                  // two or more pages: draw the arrows, "Page" and the number
    ori     a0, r0, 4                       // (delay) the run's first instruction
    j       0x804561C0                      // one page: on to the stage name
    ori     s7, r0, 1                       // (delay) s7 as the page number's call leaves it
page_buttons_:
    lui     at, 0x8045
    lw      at, PAGES(at)
    sltiu   at, at, 2
    beqz    at, 0x80456210                  // two or more pages: draw R and Z
    ori     a0, r0, 4                       // (delay) the run's first instruction
    j       0x804562B8                      // one page: on to the display order write
    nop
    if pc() > 0x80454A10 {
        error "G2 + G12 too long"
    }
    while pc() < 0x80454A10 {               // Remix's per-page hazard exceptions (unused)
        nop
    }

// ---------------------------------------------------------------------------
// G3. Stages.update_stage_icons_: Random and blank cells get the Random icon
// (a blank cell's is never drawn).
seek(0x80454800)
    sltiu   t2, t4, RANDOM                  // was: ori t2, r0, 0xDE
    beqzl   t2, 0x80454818                  // was: beql t4, t2, 0x80454818

// ---------------------------------------------------------------------------
// G4. Stick movement. Remix's right_, left_, down_ and up_ (0x804552CC-
// 0x804554A3) moved the cursor on the 6x3 grid and went on into the
// overlay's own right/left/down/up code with a spoofed slot, which plays the
// sound and updates the name, cursor and preview. Same here, on the grid.
// Note: this patch avoids "branch likely" to the instruction just after its
// delay slot; mupen64plus's dynarec ran such code differently from the
// interpreter (a horizontal no-op was taken as a move).
seek(0x804552CC)
grid_right_:
    b       grid_move_
    ori     t8, r0, 0
grid_left_:
    b       grid_move_
    ori     t8, r0, 1
grid_down_:
    b       grid_move_
    ori     t8, r0, 2
grid_up_:
    ori     t8, r0, 3
grid_move_:                                 // t8 = direction
    jal     grid_page_                      // t0 = 0x80450000, t5 = columns, a3 = page's first cell
    nop
    lbu     t2, ROW(t0)                     // t2 = row
    lbu     t3, COLUMN(t0)                  // t3 = column
    sltiu   at, t8, 2
    beqz    at, _vertical
    or      a1, t2, r0                      // (delay) a1 = new row
    jal     grid_run_                       // v0/v1 = first/last stage column of the row
    or      a0, t2, r0
    bnez    t8, _left
    addiu   t9, t3, 1                       // (delay) right: the next column...
    slt     at, v1, t9
    b       _wrap
    or      t1, v0, r0                      // ...or the row's first stage
_left:
    addiu   t9, t3, -1                      // left: the previous column...
    slt     at, t9, v0
    or      t1, v1, r0                      // ...or the row's last stage
_wrap:
    beqz    at, _commit
    nop
    or      t9, t1, r0
_commit:                                    // a1 = new row, t9 = new column
    sb      a1, ROW(t0)
    sb      t9, COLUMN(t0)
    xor     at, a1, t2
    xor     t1, t9, t3
    or      at, at, t1                      // at = 0 if the cursor didn't move
    ori     v1, r0, 1                       // v1 = spoofed slot
    xori    t1, t8, 3
    bnez    t1, _not_up
    sll     t8, t8, 2                       // (delay)
    ori     v1, r0, 6                       // up: slot 6 (as Remix's up_)
_not_up:
    bnez    at, _return
    addu    t8, t8, t0                      // (delay)
    addiu   t8, t0, 16                      // didn't move: the input routine's end
_return:
    lw      t9, grid_returns_ - 0x80450000(t8)
    lui     a1, SLOT >> 16
    ori     a1, a1, SLOT & 0xFFFF           // a1 = slot address (the overlay's right/left read it)
    jr      t9
    sw      v1, 0x0000(a1)
_vertical:
    lbu     t1, GRID_ROWS(t0)               // t1 = rows
    xori    at, t8, 3
    bnez    at, _step_ok
    ori     t4, r0, 1                       // (delay) down: step 1
    addiu   t4, t1, -1                      // up: step rows - 1
_step_ok:
    jal     grid_find_row_                  // a1 = next row with a stage, t9 = closest column
    nop
    b       _commit
    nop
grid_returns_:
    dw RETURN_RIGHT, RETURN_LEFT, RETURN_DOWN, RETURN_UP, RETURN_NONE

// grid_page_: t0 = 0x80450000, t5 = columns, a3 = the page's first cell.
// Changes t6, t7.
grid_page_:
    lui     t0, 0x8045
    lbu     t5, GRID_COLUMNS(t0)
    lw      t6, PAGE(t0)
    sll     t7, t6, 4
    sll     t6, t6, 1
    addu    t6, t6, t7                      // t6 = page * 18
    addu    a3, t6, t0
    jr      ra
    addiu   a3, a3, TABLE

// grid_run_: a0 = row; returns v0 = first and v1 = last column with a stage
// (v1 < v0 if none). Needs t5 and a3 from grid_page_; changes t6, t7.
grid_run_:
    multu   a0, t5
    mflo    t6
    addu    t6, t6, a3                      // t6 = the row's first cell
    or      v0, r0, r0
_first:
    addu    t7, t6, v0
    lbu     t7, 0x0000(t7)
    xori    t7, t7, BLANK
    bnez    t7, _last
    addiu   v1, t5, -1                      // (delay) v1 = last column
    addiu   v0, v0, 1
    bne     v0, t5, _first
    nop
    jr      ra                              // no stage: v0 = columns, v1 = columns - 1
    nop
_last:
    addu    t7, t6, v1
    lbu     t7, 0x0000(t7)
    xori    t7, t7, BLANK
    beqzl   t7, _last
    addiu   v1, v1, -1
    jr      ra
    nop

// grid_find_row_: a1 = row, t4 = step (1 down, rows - 1 up), t1 = rows,
// t3 = column. Returns a1 = the next row (after a1) that has a stage and
// t9 = its stage column closest to t3. Changes a0, a2, at, v0, v1, t6, t7.
grid_find_row_:
    or      a2, ra, r0
_next:
    addu    a1, a1, t4
    sltu    at, a1, t1
    bnez    at, _in_grid
    nop
    subu    a1, a1, t1                      // wrap
_in_grid:
    jal     grid_run_
    or      a0, a1, r0
    slt     at, v1, v0
    bnez    at, _next                       // no stage in this row
    or      t9, t3, r0                      // (delay) t9 = column
    or      ra, a2, r0
// grid_clamp_: t9 = column, clamped to v0..v1.
grid_clamp_:
    slt     at, t9, v0
    beqz    at, _above
    slt     at, v1, t9                      // (delay; still right when t9 becomes v0)
    or      t9, v0, r0
_above:
    beqz    at, _clamped
    nop
    or      t9, v1, r0
_clamped:
    jr      ra
    nop

// G13. One page: R and Z do nothing. right_check_'s page switch checks R
// (0x80454F00) and then Z; with one page both are skipped and it goes on to
// _roulette_check (0x80454FAC), so no page change, sound or preview reload.
// 0x80454F00 (lui a0, 0) jumps here; its delay slot is the original
// "ori a0, a0, 0x10" (Joypad.R, a0 being 0 there).
page_switch_:
    lw      at, 0x0024(sp)                  // at = page count (right_check_ saved it)
    sltiu   at, at, 2
    bnez    at, 0x80454FAC                  // one page: _roulette_check
    nop
    j       0x80454F08                      // two or more: check R as before
    nop
    if pc() > 0x804554A4 {
        error "G4 + G13 too long"
    }
    while pc() < 0x804554A4 {
        nop
    }

// G12/G13 hooks.
seek(0x8045607C); j page_row_               // setup_: left arrow's call    was: ori a0, r0, 4
seek(0x80456208); j page_buttons_           // setup_: R button's call      was: ori a0, r0, 4
seek(0x80454F00); j page_switch_            // right_check_: R check        was: lui a0, 0

// The overlay's jumps into Remix's right_, left_, down_ and up_.
seek(0x80454E84); j grid_right_             // right_check_ (stick right)   was: j 0x804552CC
seek_sss(0x80134208); j grid_right_         // (d-pad right)                was: j 0x804552CC
seek_sss(0x80134104); j grid_left_          //                              was: j 0x80455348
seek_sss(0x80134034); j grid_down_          //                              was: j 0x804553BC
seek_sss(0x80133F60); j grid_up_            //                              was: j 0x80455430

// ---------------------------------------------------------------------------
// G7. Stages.random_stage_roulette (Stages.asm ~2349), rewritten in place:
// Remix picked a random column and row on the 6x3 grid and only rerolled the
// bottom-right cell. Pick one of the page's stages (not Random, not blank)
// uniformly; with none, stop the roulette. Entered by a jump from
// right_check_, in its stack frame; leaves through right_check_._end
// (0x80455224) or ._update_preview (0x804551D4) as Remix's did.
seek(0x804554A4)
    lui     t1, 0x8045
    lw      a0, ROULETTE_B(t1)              // B pressed while the roulette was on
    bnezl   a0, _stop
    sw      r0, ROULETTE_B(t1)
    ori     a0, r0, 0x4000                  // Joypad.B
    jal     0x804430B0                      // Joypad.check_buttons_all_ (a1 as Remix left it)
    ori     a2, r0, 0x0002                  // PRESSED
    bnez    v0, _stop
    ori     a0, r0, 0x0024                  // (delay) Joypad.L + Joypad.CD
    jal     0x804430B0
    ori     a2, r0, 0x0006                  // RELEASED
    bnez    v0, _stop
    lui     t1, 0x8045
    lw      a0, ROULETTE_TIMER(t1)
    sltiu   t0, a0, 8                       // DELAY
    subu    t2, r0, t0
    and     a0, a0, t2                      // timer reached: restart from 0
    addiu   a0, a0, 1
    bnez    t0, 0x80455224                  // right_check_._end: not time to move yet
    sw      a0, ROULETTE_TIMER(t1)
    jal     grid_page_                      // t0 = 0x80450000, t5 = columns, a3 = page's first cell
    nop
    lbu     t1, GRID_CELLS(t0)
    or      t2, r0, r0
    or      a0, r0, r0                      // a0 = stages on the page
_count:
    addu    t3, a3, t2
    lbu     t3, 0x0000(t3)
    sltiu   t3, t3, RANDOM                  // 1 for a stage
    addiu   t2, t2, 1
    bne     t2, t1, _count
    addu    a0, a0, t3
    beqz    a0, _stop                       // no stage on the page
    nop
    jal     0x80018994                      // Global.get_random_int_: v0 = 0..a0-1
    nop
    jal     grid_page_
    addiu   t2, r0, -1
_find:                                      // t2 = the v0-th stage cell
    addiu   t2, t2, 1
    addu    t3, a3, t2
    lbu     t3, 0x0000(t3)
    sltiu   t3, t3, RANDOM
    beqz    t3, _find
    nop
    bnez    v0, _find
    addiu   v0, v0, -1
    divu    t2, t5
    mflo    t3                              // row
    mfhi    t4                              // column
    sb      t3, ROW(t0)
    sb      t4, COLUMN(t0)
    lui     a1, SLOT >> 16
    ori     a1, a1, SLOT & 0xFFFF
    ori     t0, r0, 1
    sw      t0, 0x0000(a1)                  // spoofed slot (as Remix)
    jal     0x8041309C                      // FGM.play_
    ori     a0, r0, 0x00A4                  // FGM.menu.SCROLL
    j       0x804551D4                      // right_check_._update_preview
    nop
_stop:
    lui     t1, 0x8045
    j       0x804551D4
    sw      r0, ROULETTE_TIMER(t1)          // roulette off
    if pc() > 0x80455598 {
        error "G7 too long"
    }
    while pc() < 0x80455598 {
        nop
    }

// ---------------------------------------------------------------------------
// G8. right_check_'s page switch (_end_update): after R/Z change the page,
// G5 moves a cursor that would be on a blank cell. G5 returns t1 = page,
// which the replaced line loaded; the delay slot is Remix's next line.
seek(0x80455250)
    jal     grid_validate_                  // was: lw t1, 0x0000(t0)

// G9. mnMapsInitVars (overlay, 0x80133C6C): G5 before the screen's objects
// are made, so the cursor starts on a stage.
seek_sss(0x80133D20)
    jal     grid_validate_                  // was: lui t7, 0x800A
    nop                                     // was: lbu t7, 0x4937(t7) (G5 does it)

// ---------------------------------------------------------------------------
// G10. Render.draw_texture_grid_'s loop (0x80400FE8-0x804010A7), rewritten in
// place. Its only caller is Stages.setup_ (and Render.update_live_grid_ when
// the page changes). Remix placed image i at x + column * (width + padding)
// with the passed column count, flags, colour and palette. Place it from the
// grid block instead: position (moved by the page's shift), scale and flags,
// and hide blank cells (SP_HIDDEN). It draws the block's cell count. R/Z only
// change Stages.image_table_pointer; the grid's per-frame routine
// (Render.update_live_grid_) then destroys the grid and calls this again, so
// every page is placed here. On entry 0x0008(sp) is the
// image's entry in Stages.image_table, so its cell is
// TABLE + (entry - IMAGES) / 4.
seek(0x80400FE8)
_add_texture:
    or      a0, v0, r0                      // a0 = grid object
    lw      a1, 0x0008(sp)                  // a1 = the image's entry
    addiu   sp, sp, -0x0030
    jal     0x800CCFDC                      // TEXTURE_INIT_: v0 = the image's sprite object
    lw      a1, 0x0000(a1)                  // (delay) a1 = image footer
    addiu   sp, sp, 0x0030
    lui     t4, 0x8045
    lw      a0, 0x002C(sp)                  // a0 = image index
    lbu     t5, GRID_COLUMNS(t4)
    divu    a0, t5
    addiu   a0, a0, 1
    sw      a0, 0x002C(sp)                  // images done
    mfhi    t0                              // t0 = column
    mflo    t1                              // t1 = row
    sll     t0, t0, 2
    addu    t0, t0, t4
    lwc1    f4, GRID_X(t0)
    sll     t1, t1, 2
    addu    t1, t1, t4
    lwc1    f8, GRID_Y(t1)
    jal     page_shift_                     // f4/f8 += the page's shift
    lw      t0, GRID_ICON_SCALE(t4)         // (delay)
    swc1    f4, 0x0058(v0)                  // x
    swc1    f8, 0x005C(v0)                  // y
    sw      t0, 0x0018(v0)                  // x scale
    sw      t0, 0x001C(v0)                  // y scale
    lw      t0, 0x0008(sp)
    andi    t0, t0, 0xFFFF
    srl     t0, t0, 2
    addu    t0, t0, t4
    lbu     t0, IMAGE_TO_CELL(t0)           // t0 = the cell's stage id
    lhu     t1, GRID_FLAGS(t4)
    xori    t0, t0, BLANK
    sltiu   t0, t0, 1
    sll     t0, t0, 2
    or      t1, t1, t0                      // blank: SP_HIDDEN
    sh      t1, 0x0024(v0)                  // image flags
    addiu   t1, r0, -1
    sw      t1, 0x0028(v0)                  // colour (what Stages.setup_ passes)
    sw      t1, 0x0060(v0)                  // palette (same)
    lbu     t1, GRID_CELLS(t4)
    beq     a0, t1, 0x804010A8              // _end: every cell has its image
    lw      a1, 0x0008(sp)
    addiu   a1, a1, 0x0004
    sw      a1, 0x0008(sp)                  // next entry
    b       _add_texture
    lw      v0, 0x0028(sp)                  // (delay) v0 = grid object
    if pc() > 0x804010A8 {
        error "G10 too long"
    }
    while pc() < 0x804010A8 {
        nop
    }

// ---------------------------------------------------------------------------
// G11. The overlay's mnMapsSetCursorPosition (0x80132A58-0x80132ADB, already
// Remix's: x = column * 42 + 24, y = row * 32 + 14): place and scale the
// cursor from the grid block, moved by the page's shift. Every placement of
// the cursor (made, moved, after R/Z, roulette) goes through it. a0 = cursor
// object.
seek_sss(0x80132A58)
    lw      t8, 0x0074(a0)                  // t8 = cursor sprite object
    lui     t9, 0x8045
    lbu     t6, COLUMN(t9)
    sll     t6, t6, 2
    addu    t6, t6, t9
    lwc1    f4, GRID_X(t6)
    lbu     t7, ROW(t9)
    sll     t7, t7, 2
    addu    t7, t7, t9
    lwc1    f8, GRID_Y(t7)
    // Keep the return address before the jal, not in its delay slot: there
    // ra already holds the jal's own return address.
    or      a1, ra, r0
    jal     page_shift_                     // f4/f8 += the page's shift
    lwc1    f10, GRID_CURSOR_DX(t9)         // (delay)
    add.s   f4, f4, f10
    swc1    f4, 0x0058(t8)                  // x
    lwc1    f10, GRID_CURSOR_DY(t9)
    add.s   f8, f8, f10
    swc1    f8, 0x005C(t8)                  // y
    lw      t6, GRID_CURSOR_SCALE(t9)
    sw      t6, 0x0018(t8)                  // x scale
    jr      a1
    sw      t6, 0x001C(t8)                  // y scale
    if pc() > 0x80132ADC {
        error "G11 too long"
    }
    while pc() < 0x80132ADC {
        nop
    }

// ---------------------------------------------------------------------------
// G14. The page shift table (SHIFT), no shift by default; L5 writes over it.
// It takes the first 10 words of right_check_'s L hazard toggle code
// (0x80454FE4-0x80455087), which never runs: F2 makes the layout read there
// TOURNAMENT, so the branch before it (0x80454FDC) is always taken, and no
// other code branches or jumps into it.
seek(SHIFT)
    float32 0.0, 0.0, 0.0, 0.0, 0.0
    float32 0.0, 0.0, 0.0, 0.0, 0.0
    if pc() != SHIFT_END {
        error "shift table size"
    }

// ---------------------------------------------------------------------------
// L1-L5, written by the generator for the list: Stages.stage_table_tournament
// (90 bytes), Stages.stage_table_pages[TOURNAMENT],
// Stages.tournament_hazard_mode_table (stage ids 0x00-0xD7), the grid block
// (GRID, 60 bytes) and the page shift table (SHIFT, 40 bytes).
include "stage-list-entries.asm"
