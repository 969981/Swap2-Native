using Ryujinx.Graphics.Shader.Decoders;
using Ryujinx.Graphics.Shader.IntermediateRepresentation;
using Ryujinx.Graphics.Shader.Translation;
using System;
using System.Collections.Generic;
using System.Linq;
using static Ryujinx.Graphics.Shader.Instructions.InstEmitAluHelper;
using static Ryujinx.Graphics.Shader.Instructions.InstEmitHelper;
using static Ryujinx.Graphics.Shader.IntermediateRepresentation.OperandHelper;

namespace Ryujinx.Graphics.Shader.Instructions
{
    static class AmpereOpcodes
    {
        public const int Bra = 0x947;
        public const int Brx = 0x949;
        public const int Brxu = 0x958;   // BRX on a uniform register
        public const int Exit = 0x94d;
        public const int Kill = 0x95b;
        public const int Ret = 0x950;
        public const int Call = 0x944;
        public const int Ipa = 0x326;
        public const int IpaIdx = 0x526;
        public const int Ald = 0x321;
        public const int Ast = 0x322;
        public const int Ldc = 0xb82;
        public const int Ldl = 0x983;
    }

    // Ampere opcode → emitter. ALU instructions come in operand forms (bits 9..11, AmpereOp.Form) and are registered by their 9-bit opcode; the others by the
    // whole 12-bit opcode, which is looked up first.
    static class AmpereTable
    {
        private readonly struct Entry
        {
            public readonly InstName Name;
            public readonly InstEmitter Emitter;
            public readonly InstProps Props;
            public readonly bool UniformGuard;   // a uniform-datapath instruction: its guard (12..15) names a uniform predicate
            public readonly bool WritesRd;

            public Entry(InstName name, InstEmitter emitter, InstProps props, bool uniformGuard, bool writesRd)
            {
                Name = name;
                Emitter = emitter;
                Props = props;
                UniformGuard = uniformGuard;
                WritesRd = writesRd;
            }
        }

        private static readonly Dictionary<int, Entry> _exact = new();
        private static readonly Dictionary<int, Entry> _alu = new();

        static AmpereTable()
        {
            const InstProps B = InstProps.Bra;

            // Control flow. Convergence barriers (BSSY 0x945, BSYNC 0x941, BREAK 0x942), WARPSYNC 0x948, DEPBAR 0x91a and NOP 0x918 only order the warp's
            // threads: per thread they do nothing.
            X(AmpereOpcodes.Bra, InstName.Bra, InstEmit.ABra, B, writesRd: false);
            X(AmpereOpcodes.Brx, InstName.Brx, InstEmit.ABrx, B, writesRd: false);
            X(AmpereOpcodes.Brxu, InstName.Brx, InstEmit.ABrx, B, writesRd: false);
            X(AmpereOpcodes.Exit, InstName.Exit, InstEmit.AExit, B, writesRd: false);
            X(AmpereOpcodes.Kill, InstName.Kil, InstEmit.AKill, B, writesRd: false);
            X(AmpereOpcodes.Ret, InstName.Ret, InstEmit.ARet, B, writesRd: false);
            X(AmpereOpcodes.Call, InstName.Cal, InstEmit.ACall, B, writesRd: false);
            // ERRBAR 0x9ab, which follows a MEMBAR, only orders error reporting. YIELD 0x946 (CuAssembler's sm_86 records: 0x...7946 is "YIELD ;"; from upstream Banana Native) only
            // lets the scheduler run another of the warp's paths (Resident Evil 4's 21 compute shaders with it have it after MEMBAR or ERRBAR, before a branch).
            foreach (int op in new[] { 0x918, 0x91a, 0x945, 0x941, 0x942, 0x946, 0x948, 0x9ab })
            {
                X(op, InstName.Nop, InstEmit.ANop, InstProps.None, writesRd: false);
            }

            // 0xf55 and 0xf56 move convergence barrier B15 to and from R26 around warp shuffles (BMOV): Hyrule Warriors: Age of Imprisonment's pixel shaders
            // 02e49c189b769074 and 49241cf469c76830 save it before each block of SHFL and restore it after, 16 times each. With the barriers themselves no-ops,
            // they are too: no other instruction reads R26 after them, and the general register next to the barrier field (R15) is read live by an FMUL.
            foreach (int op in new[] { 0xf55, 0xf56 })
            {
                X(op, InstName.Nop, InstEmit.ANop, InstProps.None, writesRd: false);
            }

            InstEmit.RegisterAmpereAlu(Alu, X);
            InstEmit.RegisterAmpereMemory(X);
            InstEmit.RegisterAmpereTensor(X);
            InstEmit.RegisterAmpereHalfCompare(Alu);
            InstEmit.RegisterAmpereGeometry(Alu, X);
            InstEmit.RegisterAmpereMesh(X);   // after the geometry stages' ISBERD (0x923), which it keeps outside task / mesh programs
        }

        private static void X(int opcode, InstName name, InstEmitter emitter, InstProps props, bool uniform = false, bool writesRd = true)
        {
            _exact[opcode] = new Entry(name, emitter, props, uniform, writesRd);
        }

        private static void Alu(int op9, InstName name, InstEmitter emitter, bool uniform = false, bool writesRd = true)
        {
            _alu[op9] = new Entry(name, emitter, InstProps.None, uniform, writesRd);
        }

        private static bool TryGet(int opcode, out Entry entry)
        {
            return _exact.TryGetValue(opcode, out entry) || _alu.TryGetValue(opcode & 0x1ff, out entry);
        }

        public static InstOp GetOp(ulong address, ulong lo, ulong hi)
        {
            int opcode = (int)(lo & 0xfff);

            if (TryGet(opcode, out Entry e))
            {
                return new InstOp(address, lo, hi, e.Name, e.Emitter, e.Props);
            }

            return new InstOp(address, lo, hi, InstName.Invalid, InstEmit.AUnsupported, InstProps.None);
        }

        public static bool HasUniformGuard(int opcode) => TryGet(opcode, out Entry e) && e.UniformGuard;

        // Whether the instruction reads a constant buffer word with its bank in bits 54..59: LDC, ULDC, or an ALU operation in form 3 or 5 (a uniform one has neither)
        public static bool ReadsConstantBank(AmpereOp x)
        {
            if (x.Opcode is AmpereOpcodes.Ldc or 0xab9 or 0xabb)
            {
                return true;
            }

            return !_exact.ContainsKey(x.Opcode) && _alu.TryGetValue(x.Opcode & 0x1ff, out Entry e) && !e.UniformGuard && x.Form is 3 or 5;
        }

        public static bool WritesRd(int opcode) => !TryGet(opcode, out Entry e) || e.WritesRd;
    }

    // An ALU source operand: a register, a uniform register, a 32-bit immediate or a constant buffer word, with the float or integer modifiers it carries.
    enum AKind
    {
        Reg,
        UReg,
        Imm,
        Cbuf,
        BindlessCbuf,   // cx[URb][offset]: Bank holds URb, the uniform register pair with the constant buffer's handle (ABindlessConstant)
    }

    readonly struct ASrc
    {
        public readonly AKind Kind;
        public readonly int Value;   // register number, immediate, or constant buffer byte offset
        public readonly int Bank;
        public readonly bool Neg;
        public readonly bool Abs;

        public ASrc(AKind kind, int value, int bank = 0, bool neg = false, bool abs = false)
        {
            Kind = kind;
            Value = value;
            Bank = bank;
            Neg = neg;
            Abs = abs;
        }

        public ASrc WithMods(bool neg, bool abs) => new(Kind, Value, Bank, neg, abs);

        public bool IsZeroReg => (Kind == AKind.Reg && Value == RegisterConsts.RegisterZeroIndex) || (Kind == AKind.UReg && Value == RegisterConsts.UniformZeroIndex);
    }

    static partial class InstEmit
    {
        public static void AUnsupported(EmitterContext context)
        {
            AmpereOp op = new(context.CurrOp);

            throw new NotSupportedException($"Ampere instruction {op.Opcode:x3} at 0x{context.CurrOp.Address:x} ({op.Hi:x16}{op.Lo:x16}) is not implemented");
        }

        public static void ANop(EmitterContext context)
        {
        }

        private static NotSupportedException AFail(EmitterContext context, string what)
        {
            AmpereOp op = new(context.CurrOp);

            return new NotSupportedException($"Ampere {op.Opcode:x3} at 0x{context.CurrOp.Address:x}: {what} ({op.Hi:x16}{op.Lo:x16})");
        }

        // ---- operands ----

        // A, B, C of an ALU instruction by its form. Uniform instructions name uniform registers (6 bits) in the register fields and take no constant buffer.
        // neg / abs: whether the operation has the float modifier bits (A 72 / 73, B 63 / 62, C 75 / 74); integer operations use some of them for other fields.
        private static (ASrc A, ASrc B, ASrc C) AAluSrcs(EmitterContext context, AmpereOp x, bool uniform = false, bool neg = true, bool abs = true)
        {
            AKind rk = uniform ? AKind.UReg : AKind.Reg;
            int rbits = uniform ? 6 : 8;

            ASrc Reg(int lo, int negBit, int absBit) => new(rk, x.Bits(lo, lo + rbits), 0, neg && x.Bit(negBit), abs && x.Bit(absBit));

            ASrc a = Reg(24, 72, 73);
            ASrc c64 = Reg(64, 75, 74);

            ASrc Slot1(AKind kind)
            {
                return kind switch
                {
                    AKind.Reg => Reg(32, 63, 62),
                    AKind.Imm => new ASrc(AKind.Imm, (int)x.Imm32),
                    AKind.Cbuf => ACbufOperand(context, x, neg && x.Bit(63), abs && x.Bit(62)),
                    _ => new ASrc(AKind.UReg, x.Bits(32, 38), 0, neg && x.Bit(63), abs && x.Bit(62)),
                };
            }

            int form = x.Form;

            if (uniform)
            {
                return form switch
                {
                    1 => (a, Slot1(AKind.Reg), c64),
                    2 => (a, c64, Slot1(AKind.Imm)),
                    4 => (a, Slot1(AKind.Imm), c64),
                    _ => throw AFail(context, $"uniform ALU form {form}"),
                };
            }

            return form switch
            {
                1 => (a, Slot1(AKind.Reg), c64),
                2 => (a, c64, Slot1(AKind.Imm)),
                3 => (a, c64, Slot1(AKind.Cbuf)),
                4 => (a, Slot1(AKind.Imm), c64),
                5 => (a, Slot1(AKind.Cbuf), c64),
                6 => (a, Slot1(AKind.UReg), c64),
                7 => (a, c64, Slot1(AKind.UReg)),
                _ => throw AFail(context, $"ALU form {form}"),
            };
        }

        // The second source of a two-source ALU operation: B in forms 1, 4, 5, 6; C in forms 2, 3, 7.
        private static (ASrc A, ASrc B) ASecond(EmitterContext context, AmpereOp x, bool uniform = false, bool neg = true, bool abs = true)
        {
            (ASrc a, ASrc b, ASrc c) = AAluSrcs(context, x, uniform, neg, abs);

            return (a, x.Form is 1 or 4 or 5 or 6 ? b : c);
        }

        // The only source of a one-source operation (MOV, MUFU, F2I, ...): the B slot.
        private static ASrc AOne(EmitterContext context, AmpereOp x, bool uniform = false, bool neg = true, bool abs = true)
        {
            return AAluSrcs(context, x, uniform, neg, abs).B;
        }

        private static ASrc ACbufOperand(EmitterContext context, AmpereOp x, bool neg, bool abs)
        {
            if (x.Bit(91))
            {
                return new ASrc(AKind.BindlessCbuf, x.Bits(38, 54), x.Bits(32, 38), neg, abs);   // cx[URb][offset], URb at 32 where the register form has Rb
            }

            (int bank, int offset) = AMapC0(context, x.Bits(54, 59), x.Bits(38, 54));

            return new ASrc(AKind.Cbuf, offset, bank, neg, abs);
        }

        // NVN's handle tables in c[2] and its compute tables in c[0] (dm/gfx/nvn/dmsh_abi.h DMSH_C2_* / DMSH_C0_*, which dm/tools/tests/test_dmsh_abi.py checks this line against)
        private const int C2Tex = 0x20, C2Img = 0x120, C2ImgSlots = 8, C2SepTex = 0x168, C2Samp = 0x568, C2SepSlots = 128, C0CsUbo = 0x210, C0CsSsbo = 0x310;

        // NVN2 compute shaders lay out their driver constants in c[0] per shader (the control section counts them, QueryAmpereComputeC0Layout): from 0x10, up to eight
        // push / stage constant root tables (control +0xa9..+0xb0, each rounded up to 0x10 bytes), then a 0x10-byte entry per uniform buffer slot (+0xb1), then one per
        // storage buffer slot (+0xb2), then an 8-byte handle per combined texture slot (+0xb3), per separate texture slot (+0xb4), per separate sampler slot (+0xb5) and
        // per image slot (+0xb6). They are mapped to the places the build's reflection and the host know: root table k (0..7) to c[24 + k] (matching the graphics stages'
        // c[24..31]), uniform slot r to c[0] + 0x210 + 0x10 r and storage slot s to c[0] + 0x310 + 0x10 s (NVN's compute tables), and the handles to NVN's tables in c[2]:
        // combined texture t to 0x20 + 8 t, separate texture t to 0x168 + 8 t, separate sampler s to 0x568 + 8 s, image i to 0x120 + 8 i. The order of the last four
        // is the shaders' own: Star Fox's compute shader at cs_shader.bin +0x105040 (+0xb3..+0xb6 = 4, 32, 13, 5) ORs separate texture words from c[0] 0x100..0x200 with
        // separate sampler words from 0x200..0x268 into its TEX handles and writes the image at 0x288; Resident Evil Requiem's ORs them the same way (docs/reference/shaders.md,
        // "NVN2 compute separate textures"). Mapped by the textures' order alone, separate texture t read image slot t and image i read image slot +0xb4 + i. Other offsets stay.
        // layout: +0xb1, +0xb2, +0xb3, the size, the root tables' bytes (up to eight), then +0xb4, +0xb5, +0xb6 at 12..14 (absent: 0, the form before them)
        private static (int Bank, int Offset) AMapC0(EmitterContext context, int bank, int offset)
        {
            int[] layout = bank == 0 ? context.TranslatorContext.GpuAccessor.QueryAmpereComputeC0Layout() : null;

            if (layout == null || layout.Length < 5)
            {
                return (bank, offset);
            }

            int ubos = layout[0], ssbos = layout[1], textures = layout[2], size = layout[3];
            int nPush = Math.Min(8, layout.Length - 4);
            int sepTextures = layout.Length >= 15 ? layout[12] : 0, sepSamplers = layout.Length >= 15 ? layout[13] : 0;
            int cur = 0x10;
            for (int k = 0; k < nPush; k++)
            {
                int push = (layout[4 + k] + 0xf) & ~0xf;
                if (push > 0 && offset >= cur && offset < cur + push)
                {
                    return (24 + k, offset - cur);
                }
                cur += push;
            }
            int ub = cur;
            int sb = ub + 0x10 * ubos;
            int hb = sb + 0x10 * ssbos;
            int tb = hb + 8 * textures;
            int pb = tb + 8 * sepTextures;
            int ib = pb + 8 * sepSamplers;

            if (offset >= ub && offset < sb)
            {
                return (0, C0CsUbo + (offset - ub));
            }

            if (offset >= sb && offset < hb)
            {
                return (0, C0CsSsbo + (offset - sb));
            }

            if (offset >= hb && offset < tb)
            {
                return (2, C2Tex + (offset - hb));
            }

            if (offset >= tb && offset < pb)
            {
                if (offset - tb >= 8 * C2SepSlots)
                {
                    throw AFail(context, $"NVN2 compute separate texture handle {(offset - tb) / 8} past the {C2SepSlots} slots of c[2]");
                }

                return (2, C2SepTex + (offset - tb));
            }

            if (offset >= pb && offset < ib)
            {
                if (offset - pb >= 8 * C2SepSlots)
                {
                    throw AFail(context, $"NVN2 compute separate sampler handle {(offset - pb) / 8} past the {C2SepSlots} slots of c[2]");
                }

                return (2, C2Samp + (offset - pb));
            }

            if (offset >= ib && offset < size)
            {
                if (offset - ib >= 8 * C2ImgSlots)
                {
                    throw AFail(context, $"NVN2 compute image handle {(offset - ib) / 8} past the {C2ImgSlots} image slots of c[2]");
                }

                return (2, C2Img + (offset - ib));
            }

            return (bank, offset);
        }

        // The operand's 32-bit value, modifiers not applied.
        private static Operand AGet(EmitterContext context, ASrc s)
        {
            switch (s.Kind)
            {
                case AKind.Reg:
                    return Register(s.Value, RegisterType.Gpr);
                case AKind.UReg:
                    return Register(s.Value, RegisterType.Uniform);
                case AKind.Imm:
                    return Const(s.Value);
                case AKind.BindlessCbuf:
                    if ((s.Value & 3) != 0)
                    {
                        throw AFail(context, "unaligned bindless constant buffer operand");
                    }

                    return ABindlessConstant(context, s.Bank, Const(0), s.Value);
                default:
                    if ((s.Value & 3) != 0)
                    {
                        throw AFail(context, "unaligned constant buffer operand");
                    }

                    return Cbuf(s.Bank, s.Value >> 2);
            }
        }

        // The upper word of a 64-bit operand pair.
        private static Operand AGetHigh(EmitterContext context, ASrc s)
        {
            return s.Kind switch
            {
                AKind.Reg => s.Value == RegisterConsts.RegisterZeroIndex ? Const(0) : Register(s.Value + 1, RegisterType.Gpr),
                AKind.UReg => s.Value == RegisterConsts.UniformZeroIndex ? Const(0) : Register(s.Value + 1, RegisterType.Uniform),
                AKind.Imm => Const(s.Value < 0 ? -1 : 0),
                AKind.BindlessCbuf => ABindlessConstant(context, s.Bank, Const(0), s.Value + 4),
                _ => Cbuf(s.Bank, (s.Value >> 2) + 1),
            };
        }

        // A bindless constant buffer read (bit 91), cx[URb][index + offset]: URb and URb + 1 hold the buffer's 64-bit handle in the hardware's layout, bits 0..44 the address >> 4
        // and 45..63 the size >> 4 (as NVK's nvk_bindless_cbuf). The game builds them itself: Resident Evil Requiem's pixel shaders load them with LDG.64 from its own buffers
        // and move them into uniform registers (R2UR), then read their material's constants with LDC 0x582, ULDC or an ALU operand through them; 18,605 of its shaders
        // did not translate without this. The host's own words a compute shader may take for one, its uniform entries in c[0] (DMSH_C0_CS_UBO), hold a plain address
        // instead (Donkey Kong Bananza's compute shaders use them as one, ULDC.64 then LDG): a handle has a size, so a bit at 45 or above, which no guest address has, and a
        // word without one is taken as the address itself (upstream nxnative reads its host words by the same rule, ucb_handle_addr). The word is a global load at the
        // address plus the offset, through the memory pool table the shader walks for raw global memory (GlobalToStorage.cs: an address in no pool reads 0, so a wrong
        // handle cannot fault); a read at or past a handle's size returns 0, as the hardware's does. Open: a handle of size 0 with an address (a slot the game left empty) is read as a plain address
        // where the hardware returns 0; the two cannot be told apart here. After upstream nxnative ccd834e06a39 (PRAGMATA), which reads past the size
        private static Operand ABindlessConstant(EmitterContext context, int ur, Operand index, int offset)
        {
            if (ur == RegisterConsts.UniformZeroIndex)
            {
                return Const(0);
            }

            Operand lo = Register(ur, RegisterType.Uniform);
            Operand hi = Register(ur + 1, RegisterType.Uniform);

            Operand size = context.ShiftLeft(context.ShiftRightU32(hi, Const(13)), Const(4));   // bits 45..63, << 4; at most 0x7ffff0
            Operand isHandle = context.ICompareNotEqual(size, Const(0));

            // A handle's address, 49 bits: (handle & (2^45 - 1)) << 4; a plain address as it is
            Operand baseLo = context.ConditionalSelect(isHandle, context.ShiftLeft(lo, Const(4)), lo);
            Operand baseHi = context.ConditionalSelect(isHandle,
                context.BitwiseAnd(context.BitwiseOr(context.ShiftLeft(hi, Const(4)), context.ShiftRightU32(lo, Const(28))), Const(0x1ffff)), hi);

            // The 64-bit sum with the offset sign-extended (an index plus a negative LDC offset): a negative one is past any handle's size, and moves a plain address down
            Operand add = context.IAdd(index, Const(offset));
            Operand sum = context.IAdd(baseLo, add);
            Operand carry = context.ConditionalSelect(context.ICompareLessUnsigned(sum, baseLo), Const(1), Const(0));
            Operand value = context.Load(StorageKind.GlobalMemory, sum, context.IAdd(context.IAdd(baseHi, context.ShiftRightS32(add, Const(31))), carry));

            Operand inside = context.BitwiseOr(context.BitwiseNot(isHandle), context.ICompareLessUnsigned(add, size));

            return context.ConditionalSelect(inside, value, Const(0));
        }

        private static Operand AFloat(EmitterContext context, ASrc s, Instruction fpType = Instruction.FP32)
        {
            return context.FPAbsNeg(AGet(context, s), s.Abs, s.Neg, fpType);
        }

        private static Operand AInt(EmitterContext context, ASrc s)
        {
            if (s.Abs)
            {
                throw AFail(context, "integer absolute value modifier");
            }

            Operand v = AGet(context, s);

            return s.Neg ? context.INegate(v) : v;
        }

        private static Operand ADestReg(int rd, bool uniform)
        {
            return uniform ? Register(rd, RegisterType.Uniform) : Register(rd, RegisterType.Gpr);
        }

        // The destination register field: 16..24, or 16..22 on the uniform datapath.
        private static int ARd(AmpereOp x, bool uniform) => uniform ? x.Bits(16, 22) : x.Rd;

        private static void ASet(EmitterContext context, AmpereOp x, Operand value, bool uniform = false)
        {
            context.Copy(ADestReg(ARd(x, uniform), uniform), value);
        }

        private static Operand APredReg(int index, bool uniform)
        {
            return Register(index, uniform ? RegisterType.UniformPredicate : RegisterType.Predicate);
        }

        // A predicate source: 3 bits at lo, the not bit at notBit.
        private static Operand APred(EmitterContext context, AmpereOp x, int lo, int notBit, bool uniform = false)
        {
            Operand p = APredReg(x.Bits(lo, lo + 3), uniform);

            return x.Bit(notBit) ? context.BitwiseNot(p) : p;
        }

        private static void ASetPred(EmitterContext context, int index, Operand value, bool uniform = false)
        {
            if (index != RegisterConsts.PredicateTrueIndex)
            {
                context.Copy(APredReg(index, uniform), value);
            }
        }

        // ---- control flow ----

        // BRA [.U] target: taken where the guard (handled here, not by the caller) and the condition predicate (87..90, a uniform one with bit 91) both hold.
        public static void ABra(EmitterContext context)
        {
            InstOp currOp = context.CurrOp;
            AmpereOp op = new(currOp);
            ulong target = Decoder.AmpereTarget(currOp);

            if (target == currOp.Address + Decoder.AmpereInstSize)
            {
                return;
            }

            Operand label = context.GetLabel(target);
            Operand cond = AGuardAndCondition(context, op, op.Bit(91));

            if (cond == null)
            {
                context.Branch(label);
            }
            else
            {
                context.BranchIfTrue(label, cond);
            }
        }

        // The guard (12..15) and the condition predicate (87..90) of a branch-like instruction, ANDed; null when both are always true.
        private static Operand AGuardAndCondition(EmitterContext context, AmpereOp op, bool uniformCondition)
        {
            Operand result = null;

            if (op.Pred != RegisterConsts.PredicateTrueIndex || op.PredInv)
            {
                Operand g = APredReg(op.Pred, AmpereTable.HasUniformGuard(op.Opcode));
                result = op.PredInv ? context.BitwiseNot(g) : g;
            }

            if (op.Bits(87, 90) != RegisterConsts.PredicateTrueIndex || op.Bit(90))
            {
                Operand c = APred(context, op, 87, 90, uniformCondition);
                result = result == null ? c : context.BitwiseAnd(result, c);
            }

            return result;
        }

        // BRX Ra, imm: to the next instruction + Ra + imm; the decoder found the targets in the c1 jump table. Ra holds one of the table's values, so the
        // last target is taken unconditionally. As Maxwell's Brx: when every target but the last comes after the BRX block and has it as its only
        // predecessor, the targets are chained (each checks the address on entry and goes on to the next), which structures as nested if/else; otherwise
        // the branches are emitted in descending order. Ascending sequential branches made a goto flag per target, carried around a loop that holds the BRX
        // (upstream nxnative 3100a2a0).
        public static void ABrx(EmitterContext context)
        {
            InstOp currOp = context.CurrOp;
            AmpereOp op = new(currOp);
            int startIndex = context.CurrBlock.HasNext() ? 1 : 0;

            if (context.CurrBlock.Successors.Count <= startIndex)
            {
                throw AFail(context, "BRX with no target found in the c1 jump table");
            }

            long next = (long)currOp.Address + Decoder.AmpereInstSize + op.BranchOffset;
            Operand address = context.IAdd(Register(op.Ra, op.Opcode == AmpereOpcodes.Brxu ? RegisterType.Uniform : RegisterType.Gpr), Const((int)next));
            Block[] targets = context.CurrBlock.Successors.Skip(startIndex).OrderBy(b => b.Address).DistinctBy(b => b.Address).ToArray();
            Block fallThrough = startIndex != 0 ? context.CurrBlock.Successors[0] : null;
            bool chain = true;

            // A target the BRX's own predicate can fall through to would check an address the skipped BRX never computed
            for (int i = 0; i < targets.Length - 1 && chain; i++)
            {
                chain = targets[i].Predecessors.Count == 1 && targets[i].Address > context.CurrBlock.Address && targets[i] != fallThrough;
            }

            if (chain)
            {
                for (int i = 0; i < targets.Length - 1; i++)
                {
                    context.SetBrxTarget(targets[i].Address, address, (int)targets[i].Address, targets[i + 1].Address);
                }

                context.Branch(context.GetLabel(targets[0].Address));
                return;
            }

            for (int i = targets.Length - 1; i >= 0; i--)
            {
                Operand label = context.GetLabel(targets[i].Address);

                if (i == 0)
                {
                    context.Branch(label);
                }
                else
                {
                    context.BranchIfTrue(label, context.ICompareEqual(address, Const((int)targets[i].Address)));
                }
            }
        }

        public static void AExit(EmitterContext context)
        {
            AmpereOp op = new(context.CurrOp);

            if (context.IsNonMain)
            {
                throw AFail(context, "EXIT inside a called function");
            }

            Operand lblSkip = null;

            if (op.Bits(87, 90) != RegisterConsts.PredicateTrueIndex || op.Bit(90))
            {
                lblSkip = Label();
                context.BranchIfFalse(lblSkip, APred(context, op, 87, 90));
            }

            if (context.PrepareForReturn())
            {
                context.Return();
            }

            if (lblSkip != null)
            {
                context.MarkLabel(lblSkip);
            }
        }

        public static void AKill(EmitterContext context)
        {
            AmpereOp op = new(context.CurrOp);

            if (op.Bits(87, 90) != RegisterConsts.PredicateTrueIndex || op.Bit(90))
            {
                Operand lblSkip = Label();
                context.BranchIfFalse(lblSkip, APred(context, op, 87, 90));
                context.Discard();
                context.MarkLabel(lblSkip);
            }
            else
            {
                context.Discard();
            }
        }

        // CALL.REL.NOINC target: a function call; the callee returns to the next instruction (RET.REL.NODEC, through the return offset the caller left in a
        // register, which the call itself replaces).
        public static void ACall(EmitterContext context)
        {
            if (Decoder.IsAmpereJumpCall(context.Program, context.CurrOp))
            {
                context.Branch(context.GetLabel(Decoder.AmpereTarget(context.CurrOp)));
                return;
            }

            DecodedFunction function = context.Program.GetFunctionByAddress(Decoder.AmpereTarget(context.CurrOp));

            context.Call(function.Id, false);
        }

        public static void ARet(EmitterContext context)
        {
            if (!context.IsNonMain)
            {
                throw AFail(context, "RET in the main function");
            }

            context.Return();
        }
    }
}
