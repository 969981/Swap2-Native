using System;
using System.Collections.Generic;
using System.Linq;
using Ryujinx.Graphics.Shader.Translation;

namespace Ryujinx.Graphics.Shader.StructuredIr
{
    // nxnative (after azmasm/switch2mac, MIT): a Switch 2 (NVN2) task / mesh program, translated as compute (TranslationFlags.TaskShader / MeshShader) and emitted as a
    // SPV_EXT_mesh_shader TaskEXT / MeshEXT entry point (CodeGen/Spirv/SpirvGenerator.cs GenerateMeshEntry). Its stage memory (Instructions/InstEmitAmpereMesh.cs) is,
    // by the address space each access names:
    //   the task memory: written by a task (+4 = the mesh workgroups to launch, payload from +0x10), read by its mesh workgroups (+0 their own index among
    //     those, then the payload). One TaskPayloadWorkgroupEXT variable, PayloadWords words (the layout's payload bytes, rounded up to a power of two: addresses
    //     are masked); a mesh program declares it only when it reads the payload
    //   the per-vertex planes, mesh: one 0x80-byte plane per output component in chunks of 32 vertices (vertex v, plane p at (v / 32) x planes x 0x80 + p x 0x80 +
    //     (v % 32) x 4), then the per-primitive values in chunks of 32 primitives (primitive t, value n at PrimitiveBaseWord x 4 + (t / 32) x values x 0x80 + n x 0x80 +
    //     (t % 32) x 4). Its stores go straight into the mesh outputs (CodeGenContext.MeshPlaneStore); the memory itself is one word nothing reads. A program that
    //     loads from the planes (PlanesRead: Resident Evil Requiem's 1bff38897239db8d var30 / var38 read back the positions they wrote to cull their triangles) also
    //     stores every word into a copy in shared memory (PlaneCopyMemoryId, PlaneWords + 1 words: a word past the planes lands in the last), which its loads read:
    //     on the hardware the planes are the workgroup's stage memory, read by any invocation after a barrier
    //   the shared area, mesh (control +0x5c bytes, IGpuAccessor.QueryMeshShaderSharedBytes): the stage memory right after the planes, which the program addresses
    //     with mode 0xb800 from PlaneWords x 4 on and reads and writes as workgroup memory (Final Fantasy VII Rebirth's 376 mesh programs keep 384 bytes of groupshared
    //     data there and read it back; Resident Evil Requiem's 3 only store; upstream nxnative dmsh_meshstage.py calls it the non-skew ISBE shared area). One shared
    //     array of SharedWords + 1 words (MeshSharedMemoryId), declared when the program uses the mode: word w of the stage memory at w - PlaneWords, a word outside
    //     the area in the last
    //   the primitive area, mesh: byte 3 the primitive count, 4 + n t ... primitive t's n vertex indices (n = PrimitiveVertices, the topology: 3 triangles, 1 points,
    //     as Zelda's point mesh 2582bd7ea6490d33 stores one byte per primitive at 4 + t). One word per byte (each store a whole word, so no byte merging between
    //     invocations), PrimitiveWords words, addresses masked
    // The layout (IGpuAccessor.QueryMeshShaderLayout, the job's "mesh"): max vertices, max primitives, payload bytes, the per-vertex plane codes in the order of the
    // planes (the SPH's output map in attribute-address order: 132 the point size, 0-3 position x y z w, 4 + 4 g + c generic g component c, 136 + i clip distance slot i and
    // 144 + i cull distance slot i, after the generics), then optionally -1 and the per-primitive value codes (same numbering, generic only, 133 the primitive ID and 134 the
    // viewport mask, the last; -3 for a value the program writes that no output takes: the count sets the chunk stride, values x 0x80), then optionally -2 and the generic
    // locations to declare as per-vertex outputs although the program writes none of their components (the pixel shader reads them: they hold (0, 0, 0, 1))
    class MeshShaderInfo
    {
        public const string PayloadName = "task_payload";

        // A per-primitive value no output takes (its stores are dropped)
        public const int NoOutput = -3;

        // The point size plane (OmapSystemValuesB bit 3, attribute 0x6c: before position in the planes' order); per vertex only
        public const int PointSizePlane = 4 + 4 * 32;

        // The primitive ID (OmapSystemValuesB bit 0, attribute 0x60: before position and the generic vectors in the planes' order); per primitive only, written to
        // BuiltIn PrimitiveId decorated PerPrimitiveEXT, which the fragment stage reads as its gl_PrimitiveID (Resident Evil Requiem: 1,346 mesh programs)
        public const int PrimitiveIdPlane = PointSizePlane + 1;

        // The viewport mask (the second header's OmapSystemValuesD bit 0, attribute 0x3a0: after the generic vectors), one word per primitive, bit i = drawn in viewport i;
        // per primitive only. The host draws viewport 0 only, so bit 0 clear culls the primitive: BuiltIn CullPrimitiveEXT = (mask & 1) == 0 (Mesa NAK lowers
        // gl_CullPrimitiveEXT to this mask; Final Fantasy VII Rebirth's 306 programs write 0 or 1). Not with points, whose epilogue sets the cull flag itself
        public const int ViewportMaskPlane = PrimitiveIdPlane + 1;

        // The clip and cull distances (OmapSystemValuesC bits 0..7, attributes 0x2c0 + 4 i: after the generic vectors and the colours), one float per vertex; slot i is a
        // clip distance when the control section's clip mask (+0x90) has bit i, a cull distance when its cull mask (+0x91) has it (shader_split.py mesh_facts). Per vertex
        // only, the slots compacted in slot order (ClipSlots / CullSlots): the clip distances go to the per-vertex block's BuiltIn ClipDistance array; the cull distances
        // are tested by the entry point itself (SpirvMeshEntry.cs: a primitive with one negative at all of its corners gets CullPrimitiveEXT), with no BuiltIn
        // CullDistance, which Metal lacks. Yoshi and the Mysterious Book's 5,041 mesh programs write clip distance 0, Final Fantasy VII Rebirth's 1,069 cull distance 7
        public const int ClipDistancePlane = 136;
        public const int CullDistancePlane = ClipDistancePlane + 8;
        public const int MaxDistances = 8;

        public bool IsTask { get; }
        public bool IsMesh => !IsTask;
        public int MaxVertices { get; }
        public int MaxPrimitives { get; }
        public int PayloadBytes { get; }
        public int PayloadWords { get; }
        public int[] Planes { get; }
        public int[] PrimitivePlanes { get; }
        public int[] PadLocations { get; }

        // The clip / cull distance slots the planes name, in slot order: Vulkan's ClipDistance index n is slot ClipSlots[n], the cull distance copy's n is CullSlots[n]
        public int[] ClipSlots { get; }
        public int[] CullSlots { get; }

        // Vertices per output primitive: 3 triangles, 1 points (IGpuAccessor.QueryMeshShaderTopology)
        public int PrimitiveVertices { get; }

        public int PrimitiveWords { get; }

        // A mesh program's GL depth rewrite (IGpuAccessor.QueryMeshShaderGlDepthSpecId): the SpecId of its bool constant, -1 for none
        public int GlDepthSpecId { get; init; } = -1;

        public int PayloadMemoryId { get; private set; } = -1;
        public int PlaneMemoryId { get; private set; } = -1;
        public int PrimitiveMemoryId { get; private set; } = -1;

        // A mesh program that loads from its planes (0x923 with mode 0xf800), known before any instruction is emitted (TranslatorContext.Translate), and the copy
        // of the planes those loads read (Instructions/InstEmitAmpereMesh.cs)
        public bool PlanesRead { get; init; }
        public int PlaneCopyMemoryId { get; private set; } = -1;

        // A mesh program's shared area (mode 0xb800): its bytes (control +0x5c), whether the program uses the mode (TranslatorContext.Translate), and its memory
        public int SharedBytes { get; init; }
        public bool SharedUsed { get; init; }
        public int SharedWords => (SharedBytes + 3) / 4;
        public int MeshSharedMemoryId { get; private set; } = -1;

        public MeshShaderInfo(bool isTask, int[] layout, int primitiveVertices = 3)
        {
            IsTask = isTask;
            PrimitiveVertices = primitiveVertices;

            if (layout == null || layout.Length < 3)
            {
                throw new NotSupportedException($"{(isTask ? "task" : "mesh")} program without a mesh layout (job \"mesh\": max vertices, max primitives, payload bytes, planes ...)");
            }

            MaxVertices = layout[0];
            MaxPrimitives = layout[1];
            PayloadBytes = layout[2];

            int primSplit = Array.IndexOf(layout, -1, 3);
            int padSplit = Array.IndexOf(layout, -2, 3);
            int end = layout.Length;
            int planeEnd = primSplit >= 0 ? primSplit : padSplit >= 0 ? padSplit : end;
            int primEnd = padSplit >= 0 ? padSplit : end;

            Planes = layout[3..planeEnd];
            PrimitivePlanes = primSplit >= 0 ? layout[(primSplit + 1)..primEnd] : Array.Empty<int>();
            PadLocations = padSplit >= 0 ? layout[(padSplit + 1)..end] : Array.Empty<int>();
            ClipSlots = Planes.Where(p => p >= ClipDistancePlane && p < ClipDistancePlane + MaxDistances).Select(p => p - ClipDistancePlane).OrderBy(i => i).ToArray();
            CullSlots = Planes.Where(p => p >= CullDistancePlane && p < CullDistancePlane + MaxDistances).Select(p => p - CullDistancePlane).OrderBy(i => i).ToArray();

            if (IsMesh)
            {
                if (MaxVertices <= 0 || MaxVertices > 256 || MaxPrimitives <= 0 || MaxPrimitives > 256)
                {
                    throw new NotSupportedException($"mesh program with {MaxVertices} vertices / {MaxPrimitives} primitives at most (1-256 each)");
                }

                if (Planes.Any(p => p < 0 || (p > PointSizePlane && !IsDistancePlane(p))) ||
                    PrimitivePlanes.Any(p => p != NoOutput && p != PrimitiveIdPlane && p != ViewportMaskPlane && (p < 4 || p >= 4 + 4 * 32)) || PadLocations.Any(g => g < 0 || g >= 32) ||
                    Planes.Distinct().Count() != Planes.Length || PrimitivePlanes.Where(p => p != NoOutput).Distinct().Count() != PrimitivePlanes.Count(p => p != NoOutput))
                {
                    throw new NotSupportedException($"mesh layout with a plane code out of range or repeated ({string.Join(", ", layout)})");
                }

                // A slot is a clip or a cull distance, not both (the eight hardware slots are shared: clip + cull at most 8)
                if (ClipSlots.Intersect(CullSlots).Any())
                {
                    throw new NotSupportedException($"mesh layout with a distance slot both clip and cull ({string.Join(", ", layout)})");
                }

                if (VertexLocations.Intersect(PrimitiveLocations).Any())
                {
                    throw new NotSupportedException($"mesh layout with a generic location both per vertex and per primitive ({string.Join(", ", layout)})");
                }

                if (PrimitiveVertices is not (1 or 3))
                {
                    throw new NotSupportedException($"mesh program with {PrimitiveVertices} vertices per primitive (job \"mesh_topology\": 1 points or 3 triangles)");
                }

                // Points need their size written (Vulkan without maintenance5): a point program that writes none would take NVN's point size state, which the
                // program does not know
                if (PrimitiveVertices == 1 && !Planes.Contains(PointSizePlane))
                {
                    throw new NotSupportedException($"point mesh program without a point size plane ({string.Join(", ", layout)})");
                }

                // Points cull through CullPrimitiveEXT in the epilogue (the points past the count), which would overwrite the mask's flag; none is known
                if (PrimitiveVertices == 1 && PrimitivePlanes.Contains(ViewportMaskPlane))
                {
                    throw new NotSupportedException($"point mesh program with a viewport mask ({string.Join(", ", layout)})");
                }
            }
            else if (Planes.Length != 0 || PrimitivePlanes.Length != 0 || PadLocations.Length != 0)
            {
                throw new NotSupportedException("task program with mesh output planes in its layout");
            }

            PayloadWords = PowerOfTwo(Math.Max(4, (PayloadBytes + 3) / 4));
            PrimitiveWords = PowerOfTwo(4 + PrimitiveVertices * Math.Max(1, MaxPrimitives));
        }

        public static bool IsDistancePlane(int p)
        {
            return p >= ClipDistancePlane && p < CullDistancePlane + MaxDistances;
        }

        public static int Chunks(int n)
        {
            return (n + 31) / 32;
        }

        // Words of one 32-vertex chunk, and of one 32-primitive chunk of the per-primitive values, which start after the vertex chunks
        public int VertexChunkWords => Planes.Length * 32;
        public int PrimitiveBaseWord => Chunks(MaxVertices) * VertexChunkWords;
        public int PrimitiveChunkWords => PrimitivePlanes.Length * 32;
        public int PlaneWords => PrimitiveBaseWord + Chunks(MaxPrimitives) * PrimitiveChunkWords;

        // The generic locations of the per-vertex outputs (the planes' and the padded ones) and of the per-primitive outputs
        public IEnumerable<int> VertexLocations => Planes.Where(p => p >= 4 && p < PointSizePlane).Select(p => (p - 4) >> 2).Concat(PadLocations).Distinct().OrderBy(g => g);
        public IEnumerable<int> PrimitiveLocations => PrimitivePlanes.Where(p => p != NoOutput && p != PrimitiveIdPlane && p != ViewportMaskPlane).Select(p => (p - 4) >> 2).Distinct().OrderBy(g => g);

        private static int PowerOfTwo(int n)
        {
            int p = 1;
            while (p < n)
            {
                p <<= 1;
            }

            return p;
        }

        public void Declare(ShaderProperties properties)
        {
            if (IsTask)
            {
                DeclarePayload(properties);
            }
            else if (PlaneMemoryId < 0)
            {
                PlaneMemoryId = properties.AddSharedMemory(new MemoryDefinition("mesh_vertex_planes", AggregateType.Array | AggregateType.U32, 1));
                PrimitiveMemoryId = properties.AddSharedMemory(new MemoryDefinition("mesh_primitives", AggregateType.Array | AggregateType.U32, PrimitiveWords));

                if (PlanesRead)
                {
                    PlaneCopyMemoryId = properties.AddSharedMemory(new MemoryDefinition("mesh_plane_copy", AggregateType.Array | AggregateType.U32, PlaneWords + 1));
                }

                if (SharedUsed && SharedBytes > 0)
                {
                    MeshSharedMemoryId = properties.AddSharedMemory(new MemoryDefinition("mesh_isbe_shared", AggregateType.Array | AggregateType.U32, SharedWords + 1));
                }
            }
        }

        // The task memory: a task's always, a mesh program's when it reads more than its word 0 (Instructions/InstEmitAmpereMesh.cs)
        public void DeclarePayload(ShaderProperties properties)
        {
            if (PayloadMemoryId < 0)
            {
                PayloadMemoryId = properties.AddSharedMemory(new MemoryDefinition(PayloadName, AggregateType.Array | AggregateType.U32, PayloadWords));
            }
        }

        public static MeshShaderInfo Create(TranslationFlags flags, IGpuAccessor gpuAccessor, bool planesRead = false, bool sharedUsed = false)
        {
            bool task = flags.HasFlag(TranslationFlags.TaskShader);
            if (!task && !flags.HasFlag(TranslationFlags.MeshShader))
            {
                return null;
            }

            if (task && flags.HasFlag(TranslationFlags.MeshShader))
            {
                throw new NotSupportedException("a program cannot be both a task and a mesh program");
            }

            return new MeshShaderInfo(task, gpuAccessor.QueryMeshShaderLayout(), task ? 3 : gpuAccessor.QueryMeshShaderTopology())
            {
                GlDepthSpecId = gpuAccessor.QueryMeshShaderGlDepthSpecId(),
                PlanesRead = !task && planesRead,
                SharedBytes = task ? 0 : gpuAccessor.QueryMeshShaderSharedBytes(),
                SharedUsed = !task && sharedUsed,
            };
        }
    }
}
