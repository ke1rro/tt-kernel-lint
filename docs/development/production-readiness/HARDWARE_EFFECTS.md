# Hardware effects of Tensix instructions

This page documents the table in `tt_kernel_lint/src/ttkl/contract/hardware_effect.cpp`. It says which persistent state each instruction word can touch.

Wormhole has 128 opcodes, Blackhole 137. `ckernel_ops.h`, `assembly.yaml` and the simulator agree on both sets. Every other opcode is unassigned and gives an unresolved write.

## Sources

| Short name | Source                                                                                                           | Revision       |
| ---------- | ---------------------------------------------------------------------------------------------------------------- | -------------- |
| ISA        | `tt-isa-documentation`, pages in `TensixTile/TensixCoprocessor/`                                                 | `36f660f9d9e2` |
| ops, yaml  | TT-Metal, `tt_metal/tt-llk/tt_llk_{wormhole_b0,blackhole}/{common/inc/ckernel_ops.h,instructions/assembly.yaml}` | `07fac6de536e` |
| ttsim      | simulator, `src/tensix.cpp`. Evidence of behavior only                                                           | `3006b5c085b6` |

The ISA pages are the first authority. They mark some behavior of current silicon as not guaranteed. The table uses such behavior only to make an effect wider.

## Rules

- An unknown bit makes an effect wider. It never removes one. The test `UnknownBitsNeitherDropNorPromiseAnEffect` checks this for every opcode and every contiguous range of unknown bits.
- An absent address means any part of the space, not one unknown word.
- `value` is present only if the instruction alone determines it. Values that come from GPRs or `LReg[0]` are absent.
- Undefined behavior gives an unresolved write, unless the ISA names the state it touches.
- An effect is a "may" effect. The table does not know the lane mask, the lane configuration or the selected configuration bank.
- `HardwareEffect::is_certain` says that the instruction accesses the address for every value of the unknown bits. The same test checks that an effect which is certain for a partly known word is certain for each exact word.

## Instructions with an effect

| Opcode          | Instruction                  | Effect                                                                                                                     | Source                                               |
| --------------- | ---------------------------- | -------------------------------------------------------------------------------------------------------------------------- | ---------------------------------------------------- |
| `01`            | MOP                          | reads the macro-operation template                                                                                         | ISA `MOPExpander.md:13-60`                           |
| `03`            | MOP_CFG                      | writes macro-operation word 9 (`MaskHi`), bits 15:0. Stays until the next MOP_CFG                                          | ISA `MOPExpander.md:20,230`                          |
| `04`            | REPLAY                       | bit 0 set: writes slots. Clear: reads slots. Start in 18:14, count in 9:4                                                  | ISA `REPLAY.md`                                      |
| `05`            | RESOURCEDECL (BH)            | unresolved. Changes the stall rules of Auto TTSync, which no space models                                                  | ISA `RESOURCEDECL.md`, `BabyRISCV/AutoTTSync.md:217` |
| `1a`-`1c`, `1e` | SETASHRMH0, H1, V, SETASHRMH | unresolved. They set shift masks. No ISA page                                                                              | yaml                                                 |
| `1d`            | SETPKEDGOF                   | unresolved. "Packer row/column offsets to zero out edges". No ISA page                                                     | yaml WH 703, BH 775                                  |
| `40`            | XMOV                         | writes configuration anywhere. Destination comes from `THCON_SEC0_REG6`                                                    | ISA `XMOV.md:3,28`                                   |
| `43`            | UNPACR_NOP (WH)              | mode bits 2:0 equal 4: unresolved MMIO write. Other modes: none                                                            | ISA `UNPACR_NOP.md:14,306-339`                       |
| `44`, `4b`      | RSTDMA, TBUFCMD              | unresolved. "Soft reset of TDMA engine", "reserved". No ISA page                                                           | yaml WH 1385, 1552                                   |
| `48`            | REG2FLOP                     | bits 21:20 = 0: writes word `THCON base + bits 12:6`, four words if bits 23:22 = 0. Bit 21 set: none. Otherwise unresolved | ISA `REG2FLOP.md`, ttsim 3953                        |
| `4a`            | PACR_SETREG                  | unresolved MMIO write. The base comes from TDMA-RISC state                                                                 | ISA `PACR_SETREG.md:29`                              |
| `66`            | STOREIND                     | bit 23 set (L1) or bits 23:22 = 0 (Src): none. Otherwise unresolved MMIO write                                             | ISA `STOREIND.md:13,104`                             |
| `67`            | STOREREG                     | target `0xFFB00000 + 4 * bits 17:0`. NoC overlay (`0xFFB4____` to `0xFFB7____`): none. Otherwise unresolved                | ISA `STOREREG.md`, ttsim 4197                        |
| `70`-`99`       | SFPU, except `91` and `93`   | see below                                                                                                                  | ISA page of each instruction                         |
| `91`            | SFPCONFIG                    | writes SFPU word `bits 7:4`, except 9 and 10. Immediate forms give mask and value                                          | ISA `SFPCONFIG.md:35-125`                            |
| `93`            | SFPLOADMACRO                 | reads sequence `4 + bits 23:22`. The sequence decides about templates and options                                          | ISA `SFPLOADMACRO.md`                                |
| `b0`            | WRCFG                        | writes word `bits 10:0`. Bit 15 set: the aligned group of four words                                                       | ISA `WRCFG.md:22-41`, ttsim 5896                     |
| `b2`            | SETC16                       | writes thread word `bits 23:16`, mask `0xffff`, value `bits 15:0`                                                          | ISA `SETC16.md`, ttsim 5929                          |
| `b3`-`b6`       | RMWCIB0 to RMWCIB3           | writes byte `opcode - 0xb3` of word `bits 7:0`, mask 23:16, data 15:8                                                      | ISA `RMWCIB.md`, ttsim 5952                          |
| `b7`            | STREAMWRCFG (BH)             | writes word `bits 10:0`                                                                                                    | ISA `STREAMWRCFG.md`                                 |
| `b8`            | CFGSHIFTMASK (BH)            | writes word `bits 7:0`. The value depends on the old value and a scratch word                                              | ISA `CFGSHIFTMASK.md:38-67`, ttsim 5977              |

Bank sizes in words: configuration 188 (WH) and 224 (BH), thread configuration 57 and 68, `THCON` base 52 and 64, `GLOBAL` base 152 and 180. They come from `cfg_defines.h`.

### Special configuration words

- **Bank switch.** Thread word 0 (`CFG_STATE_ID`) selects the bank that the thread sees. Writing it also gives a configuration write without address. ISA `BackendConfiguration.md:16`.
- **Reset.** WRCFG of word 4 (`STATE_RESET_EN`) clears every word below the `GLOBAL` base. It also gives a configuration write without address. RMWCIB of this word clears nothing. ISA `BackendConfiguration.md:89,107-108`.
- **Index out of range.** For WRCFG, RMWCIB, SETC16 and CFGSHIFTMASK, silicon ignores or aliases it, without guarantee. The table reports the whole space. For REG2FLOP and STREAMWRCFG it is undefined behavior, so the write is unresolved.

### SFPU instructions

**Template write.** Any SFPU instruction except SFPCONFIG and SFPLOADMACRO with destination 12 to 15 is not executed. Its own bits go to template `destination - 12`. This holds while `DISABLE_BACKDOOR_LOAD` (lane configuration bit 1) is clear, which is the default. ISA `SFPCONFIG.md:54-56,138`. The destination is in bits 23:20 for SFPLOAD, SFPLOADI, SFPSTORE and SFPLUT, and in bits 7:4 for all others.

One word cannot tell which case holds, so the table reports the template write and the constant reads of the executed form. No TT-Metal code that we found sets the bit, and comments say that it must stay clear: `ckernel_sfpu_topk_xl.h:449,761`, `ckernel_sfpu_mul_int32.h:117`. The analysis drops the reads if no write in the thread can set the bit. It assumes that the bit is clear when the kernel starts.

**Constant reads.** A source register 11 to 14 reads a programmable constant.

| Sources                                     | Instructions                                                                                              |
| ------------------------------------------- | --------------------------------------------------------------------------------------------------------- |
| C (11:8)                                    | DIVP2, EXEXP, EXMAN, IADD, SHFT, SETCC, ABS, AND, OR, NOT, LZ, SETEXP, SETMAN, SETSGN, XOR, CAST          |
| A (19:16), B (15:12), C                     | MAD, ADD, MUL, MUL24. With modifier bit 2, A comes from `LReg[7]`, so any constant may be read            |
| C, and B in some modes                      | SHFT2 (modes 5 and up), STOCH_RND (modes 4, 5), ARECIP (mode 1), AND and OR on Blackhole (modifier bit 0) |
| C and destination                           | SWAP, LE, GT                                                                                              |
| destination                                 | STORE, MULI, ADDI                                                                                         |
| C as a register or as a configuration index | MOV. With modifier bit 3 it reads templates, sequences, options or the lane configuration                 |
| none                                        | LOAD, LOADI, LUT, LUTFP32, PUSHC, POPC, ENCC, COMPC, TRANSP, NOP                                          |

**SFPLOADMACRO.** The sequence has one byte for each sub-unit. Bits 2:0 select what the sub-unit runs, and values 4 to 7 select template 0 to 3. Bits 5:3 are the delay. The options word gives the store mode and the kind of delay, so it matters only if the sequence stores or delays something. `RegistersUsedBySequence()` implements this. The table reports only the read of the sequence, because the word does not determine the rest. The analysis follows the two SFPLOADI that fill `LReg[0]` before SFPCONFIG, so it knows most sequences. Without the content, every template and the options may be used. ISA `SFPLOADMACRO.md`, functional model.

**Unused template words.** LLK stores 0 in the words of a masked loop that the flags in word 1 disable. The analysis assumes that a word 0 never runs. Opcode 0 is no instruction: both simulators stop when the flags enable such a word, and give the right tile when they do not ([evidence](evidence/unused-template-word.json)).

**Data registers.** The table reports which of `LReg[0]` to `LReg[7]` an instruction reads and loads. Operations such as `cumsum_tile` and `ema_tile` keep a result there between calls. Simulators of both architectures confirm that another operation in between destroys it ([Wormhole](evidence/sfpu-data-registers-wormhole-simulator.json), [Blackhole](evidence/sfpu-data-registers-blackhole-simulator.json)). Limits:

- A register counts as loaded even if only the enabled lanes load it.
- SFPTRANSP and loads of half a register are not reported as reads of the old value.
- Extra writes that the lane configuration enables (`ENABLE_DEST_INDEX`) are not reported.
- After SFPLOADMACRO any data register may be loaded, because its templates run later.

**Vector code of SFPI.** The SFPI compiler chooses the data registers, so every SFPI builtin that returns a vector may load any of them. The compiler also records repeated SFPI code in replay slots by itself. It only avoids the slots that the same function records, so an outlined function can overwrite the slots of another operation ([Wormhole](evidence/compiler-recording-wormhole-simulator.json), [Blackhole](evidence/compiler-recording-blackhole-simulator.json)). Such a builtin may therefore load any replay slot. The compiler does not record raw `.ttinsn` words.

**Lane configuration.** Every SFPU instruction depends on it, and so do MOVA2D, MOVB2D, MOVD2A and MOVD2B. The table does not report these reads. A contract for an SFPU operation must name the lane configuration itself.

## Volatile state

These instructions have no effect in the table: `02`, `08`-`0c`, `10`-`18`, `21`-`3a`, `41`, `42`, `43` (BH), `45`, `46`, `49`, `50`-`64`, `68`, `a0`-`a7`, `b1`, as far as they are assigned.

| State                                       | Why it is volatile                        | Can it make "satisfied" wrong?                                                                                    |
| ------------------------------------------- | ----------------------------------------- | ----------------------------------------------------------------------------------------------------------------- |
| GPRs                                        | operands of later instructions            | **Yes.** WRCFG and REG2FLOP copy them into configuration. The address is still reported, the value is not         |
| SFPU lane flags and flag stack              | meant to be restored inside each LLK call | **Yes.** They survive a call. A function that leaves lanes disabled changes the next one. The table cannot see it |
| `SetRegBase` and scalers of TDMA-RISC       | written only by RISC stores               | only with PACR_SETREG or UNPACR_NOP mode 4, which are unresolved                                                  |
| Address counters, RWCs, fidelity phase      | set at the start of each operation        | **Yes**, if an operation relies on a counter that its init set. No contract covers this                           |
| Unpacker context counter                    | alternates with each unpack               | **Yes**, if RISC code and hardware disagree on the context                                                        |
| Src, Dst, L1 data, exponent histogram, PRNG | data                                      | no                                                                                                                |
| Semaphores, mutexes, stalls                 | order, not configuration                  | no, but the table says nothing about order                                                                        |

CONV3S1, CONV3S2, MPOOL3S1, MPOOL3S2, APOOL3S1, APOOL3S2 and MFCONV3S1 only touch Dst (ISA `MatrixUnit.md:61-63`). MOVDBGB2D, TRNSPSRCA, RAREB and SETIBRWC have no ISA page. They are volatile on the word of the yaml file only.

RDCFG and CFGSHIFTMASK read configuration. The table does not report reads of configuration.

## Disagreements between sources

| Topic                        | Sources                                                                                               | Choice                                        |
| ---------------------------- | ----------------------------------------------------------------------------------------------------- | --------------------------------------------- |
| REG2FLOP with size 2         | yaml: 16 bits. LLK comment "16-bit write" (`cpack_common.h:660`). ISA and ttsim: the whole word       | whole word                                    |
| REPLAY fields                | ops and yaml: 10-bit start and length. ISA: 5 and 6 bits, silicon ignores the rest                    | ISA. A range past slot 31 is the whole buffer |
| WRCFG index                  | ops: 15 bits. ISA: 11 bits                                                                            | ISA                                           |
| WRCFG, four words, unaligned | ISA: silicon ignores the low two bits. ttsim refuses it                                               | aligned group                                 |
| MOP_CFG value                | ops: 24 bits. ISA: 16 bits                                                                            | ISA                                           |
| CONV, POOL                   | yaml: convolution and pooling. ISA: removed, only touch Dst                                           | ISA                                           |
| REG2FLOP on Blackhole        | ISA: works, not guaranteed. ttsim refuses it                                                          | ISA                                           |
| SFPLOADMACRO                 | ISA: complete model. ttsim refuses it and ignores template writes                                     | ISA. The simulator cannot confirm it          |
| RESOURCEDECL                 | yaml: resource bitmap with linger time. ISA: describes Quasar and refers to Auto TTSync for Blackhole | unresolved                                    |

## Comparison with the prototype

All instruction words were extracted from the inlined IR of the captured kernels: 2136 Wormhole modules and 3627 Blackhole modules. Twelve Blackhole contexts are missing, because the prototype cannot compile them (`sdpa_chunk_compile_limits`). The decoder of the prototype was copied into the comparison.

| Corpus                    | Words  | Distinct | Distinct with a difference |
| ------------------------- | ------ | -------- | -------------------------- |
| Wormhole                  | 161452 | 1578     | 14                         |
| Blackhole                 | 267159 | 1954     | 14                         |
| Wormhole math, macros on  | 56700  | 1158     | 59                         |
| Blackhole math, macros on | 91903  | 1533     | 73                         |

The captured corpus defines `DISABLE_SFPLOADMACRO`. The last two rows analyze the math contexts again without this define. Nothing that the prototype reports is lost. The table adds:

| Added effect                           | Occurrences WH, BH                           | Reason                                                                                  |
| -------------------------------------- | -------------------------------------------- | --------------------------------------------------------------------------------------- |
| MOP reads the template                 | 3113, 4836                                   | the prototype does not model it                                                         |
| MOP_CFG writes the mask                | 28, 56                                       | missed. `transpose_dest`, `sdpa_custom_mm_reuse_dest_srcb`                              |
| SETC16 of the bank selector            | 26, 0                                        | missed as a bank switch. `fast_tilize`                                                  |
| STOREREG with a partly unknown address | 10, 10                                       | `llk_pop_tiles` and `llk_push_tiles` with an unknown buffer index                       |
| template writes and SFPLOADMACRO reads | only with macros on, 194 and 292 macro reads | missed. For example `exp_init`, `_init_where_`, `binary_max_min_init`, `mul_int32_init` |

The prototype also swaps the operands of the blocking store `sw $0, ($1)`. Its constraints are `=r,r,0`, so argument 0 is the address and argument 1 the value. In the corpus this hides nothing: all these stores go to the PC buffer.

## Inline assembly in the corpus

| Text                                   | WH     | BH     | Class  | Lowering                                                                                  |
| -------------------------------------- | ------ | ------ | ------ | ----------------------------------------------------------------------------------------- |
| `.ttinsn $0`                           | 107576 | 179922 | effect | decode the operand                                                                        |
| `sw; lw; andi` or `sw; lw; and x0`     | 5196   | 8725   | effect | store of argument 1 to argument 0                                                         |
| `pack $0, $1, $2`                      |        | 228    | effect | builds an instruction word: `($1 & 0xffff) \| ($2 << 16)`. Without it the word is unknown |
| `lw; and`                              | 59     | 101    | benign | load                                                                                      |
| `.reloc 0b, R_RISCV_NONE`              | 2136   | 3627   | benign | none                                                                                      |
| `nop`                                  | 278    | 529    | benign | none                                                                                      |
| `ebreak`                               | 93     | 93     | benign | the path ends                                                                             |
| `fence`                                |        | 3647   | benign | RISC memory order                                                                         |
| `csrrs` or `csrrc` on `0x7c0`, 3 forms |        | 21     | benign | RISC data cache switch, no Tensix state                                                   |

Match these strings exactly. Treat every other string as an unresolved write.

## Advice for the lowering

- **Unknown opcode bits.** 849 words on Wormhole and 1712 on Blackhole have unknown opcode bits. The macros add the fields, so an unbounded operand may carry into the opcode. The largest source is `set_dst_write_addr`. The constant part of the sum still names the opcode. Using it needs the assumption that every operand fits its field. Report this assumption.
- **RISC stores.** Stores to the instruction buffer, `TENSIX_CFG`, `ConfigDualWrite` (BH) and the macro-operation registers need their own handling. A store to word 4 of a bank clears it.
- **Stack variables.** `sync_regfile_write` stores to a volatile local variable. The prototype cannot resolve this address. It is harmless.

## Open questions

1. What do SETPKEDGOF, SETASHRM\*, RSTDMA and TBUFCMD change? TT-Metal does not use them.
2. Does any LLK function return with lanes disabled? Every explicit SFPENCC word in the corpus is `0x8a000000`, which enables all lanes. SFPSETCC and the compiler-generated condition code were not checked.
3. The template writes and SFPLOADMACRO rest on the ISA pages and on LLK code. No simulator run confirms them.
