/* Compiled at the end of port/hasm/script_fx.c for the script family (build.py 'expose'): the interpreter's native
 * routines are static, reached through its table sScriptNatives (D_800886A4). */
s32 fuzz_scriptNative(s32 index, s32 *rec);
s32 fuzz_scriptNative(s32 index, s32 *rec) { return sScriptNatives[index](rec); }
