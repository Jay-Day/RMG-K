# fblock seed files

Read-only lists of frame buffer copy loops, one file per ROM, named by the ROM's MD5.
With the Enhanced frame buffer setting on (`RMGK_FBSPLIT=1 RMGK_FBLOCK=1`), the list for the running ROM is merged
with the user's own learned list (`<user data>/fblock/<MD5>.txt`) at ROM start. A load that is
in neither list is learned at its first read. Each entry carries a hash of the code around it
and is used only where that code matches.

Lines: `learn <load pc> <code hash> <width> <store pc>...`. `reject` lines are ignored.
