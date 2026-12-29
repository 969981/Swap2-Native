using Ryujinx.Graphics.Shader.StructuredIr;
using System;
using System.Collections.Generic;
using System.Linq;
using static Spv.Specification;

namespace Ryujinx.Graphics.Shader.CodeGen.Spirv
{
    using SpvInstruction = Spv.Generator.Instruction;
    using SpvLiteralInteger = Spv.Generator.LiteralInteger;

    // nxnative (after azmasm/switch2mac, MIT: their SpirvGenerator.GenerateMeshEntry, there for Metal through SPIRV-Cross; here for Vulkan 1.3 with SPV_EXT_mesh_shader):
    // the entry point of a Switch 2 task / mesh program (StructuredIr/MeshShaderInfo.cs). The translated program is function 0, a compute body whose early returns
    // stay legal. The entry point, "main", calls it between two workgroup barriers and hands its stage memory over:
    //   task (TaskEXT): before the body the task memory's word 1 (mesh workgroups to launch) is 0; after it OpEmitMeshTasksEXT(word 1, 1, 1, payload) ends every
    //     invocation (switch2mac also cleared word 0, which a mesh workgroup reads as its own index: InstEmitAmpereMesh.cs)
    //   mesh (MeshEXT): OpSetMeshOutputsEXT(max vertices, max primitives) first (no output is written before it), then the outputs that start as (0, 0, 0, 1) set,
    //     the body (its plane stores land in the outputs at once, MeshPlaneStore below), then every primitive's indices from the primitive area: the program's
    //     indices (each clamped below max vertices) for t below the primitive count (byte 3); from there to max primitives a triangle is (0, 0, 0), degenerate,
    //     and a point (which cannot be degenerate) is index 0 with CullPrimitiveEXT set (MeshShaderInfo.PrimitiveVertices: 1 points, 3 triangles);
    //     with a GL depth constant (MeshShaderInfo.GlDepthSpecId), z' = z / 2 + w / 2 of every vertex when it is true, as vk_android_spv.gl_depth does a vertex shader's
    //     with cull distances (MeshShaderInfo.CullSlots), a primitive is culled when one of its cull distances is negative at all of its corners (Vulkan's rule,
    //     FOrdLessThan: -0.0 and NaN are not negative), tested here from a workgroup copy of the cull distance planes (mesh_cull_distance, starting as 0) through the same
    //     clamped indices, and the result goes to CullPrimitiveEXT: no BuiltIn CullDistance, which Metal does not have (SPIRV-Cross drops gl_CullDistance from the
    //     per-vertex struct and keeps its stores) and a Vulkan device may lack (shaderCullDistance; PanVK)
    // Outputs: the position in a per-vertex block array (BuiltIn Position, then BuiltIn PointSize when the planes have the point size, then BuiltIn ClipDistance float[clip slots]
    // when the planes have them, starting as 0: a distance the program does not write does not clip), one vec4 array per per-vertex generic location at Location g (as this translator's vertex
    // shaders number theirs), one vec4 array per per-primitive location at Location g decorated PerPrimitiveEXT, the primitive ID (BuiltIn PrimitiveId, PerPrimitiveEXT int[max primitives]) when the layout has its plane, PrimitiveTriangleIndicesEXT uvec3[max primitives]
    // (points: PrimitivePointIndicesEXT uint[max primitives]), and CullPrimitiveEXT bool[max primitives] for points, for a layout with the viewport mask (starting as
    // false; the mask's plane store sets it to (mask & 1) == 0, MeshShaderInfo.ViewportMaskPlane; with cull distances too, the mask goes to a workgroup copy,
    // mesh_viewport_mask, starting as 1, and the epilogue sets the flag from both) and for a layout with cull distances.
    // SPIR-V 1.4: the entry point lists every global variable.
    // Dropped from switch2mac's Metal path: the per-vertex outputs at every location 0-5 whether written or not (Metal refused a mesh pipeline missing a fragment
    // input; here only the layout's padded locations are added), the 1024 mesh workgroup bound of a Metal object function (here 65535, Vulkan's
    // maxMeshWorkGroupCount minimum), SetMeshOutputsEXT after the body with the program's own count (Vulkan: before any output write; the unused primitives are
    // degenerate instead)
    static class SpirvMeshEntry
    {
        private const uint MaxMeshWorkgroups = 65535;

        public static void Generate(CodeGenContext context, MeshShaderInfo mesh)
        {
            context.AddCapability(Capability.MeshShadingEXT);
            context.AddExtension("SPV_EXT_mesh_shader");

            SpvInstruction tVoid = context.TypeVoid(), tU32 = context.TypeU32(), tF32 = context.TypeFP32(), tBool = context.TypeBool();
            SpvInstruction tVec4 = context.TypeVector(tF32, 4), tUVec3 = context.TypeVector(tU32, 3);
            SpvInstruction U(uint v) => context.Constant(tU32, v);
            uint threads = (uint)Math.Max(1, context.Definitions.ComputeLocalSizeX * context.Definitions.ComputeLocalSizeY * context.Definitions.ComputeLocalSizeZ);
            List<SpvInstruction> io = new(context.GetMainInterface());

            SpvInstruction lidVar = context.Variable(context.TypePointer(StorageClass.Input, tU32), StorageClass.Input);
            context.Decorate(lidVar, Decoration.BuiltIn, (SpvLiteralInteger)BuiltIn.LocalInvocationIndex);
            context.AddGlobalVariable(lidVar);
            io.Add(lidVar);

            SpvInstruction payload = mesh.PayloadMemoryId >= 0 ? context.SharedMemories[mesh.PayloadMemoryId] : null;
            SpvInstruction pPayload = context.TypePointer(StorageClass.TaskPayloadWorkgroupEXT, tU32);
            SpvInstruction pWg = context.TypePointer(StorageClass.Workgroup, tU32);
            SpvInstruction pOutF32 = context.TypePointer(StorageClass.Output, tF32), pOutVec4 = context.TypePointer(StorageClass.Output, tVec4);

            SpvInstruction posVar = null, idxVar = null, cullVar = null, primIdVar = null;
            bool points = mesh.IsMesh && mesh.PrimitiveVertices == 1;
            bool pointSize = mesh.IsMesh && mesh.Planes.Contains(MeshShaderInfo.PointSizePlane);
            bool viewportMask = mesh.IsMesh && mesh.PrimitivePlanes.Contains(MeshShaderInfo.ViewportMaskPlane);
            int nClip = mesh.IsMesh ? mesh.ClipSlots.Length : 0, nCull = mesh.IsMesh ? mesh.CullSlots.Length : 0;
            // The per-vertex block's members: Position, then PointSize and ClipDistance when present
            int clipMember = pointSize ? 2 : 1;
            Dictionary<int, SpvInstruction> generics = new(), primGenerics = new();

            if (mesh.IsMesh)
            {
                List<SpvInstruction> members = new() { tVec4 };
                if (pointSize)
                {
                    members.Add(tF32);
                }

                // Arrays of their own (no layout decoration another use of the same type could bring onto an output)
                if (nClip != 0)
                {
                    context.AddCapability(Capability.ClipDistance);
                    members.Add(context.TypeArray(tF32, U((uint)nClip), true));
                }

                SpvInstruction perVertex = context.TypeStruct(true, members.ToArray());
                context.Decorate(perVertex, Decoration.Block);
                // Invariant position under relaxed precision, as the vertex stages' gl_Position (Declarations.cs): a draw with a depth pre-pass and then EQUAL (foliage drawn
                // by mesh programs) must compute the same position in both programs, which relaxed precision (no NoContraction) does not promise otherwise
                // (docs/reference/shaders.md#a-mesh-programs-position-was-not-invariant)
                if (context.HostCapabilities.ReducedPrecision)
                {
                    context.MemberDecorate(perVertex, 0, Decoration.Invariant);
                }
                context.MemberDecorate(perVertex, 0, Decoration.BuiltIn, (SpvLiteralInteger)BuiltIn.Position);
                if (pointSize)
                {
                    context.MemberDecorate(perVertex, 1, Decoration.BuiltIn, (SpvLiteralInteger)BuiltIn.PointSize);
                }
                if (nClip != 0)
                {
                    context.MemberDecorate(perVertex, clipMember, Decoration.BuiltIn, (SpvLiteralInteger)BuiltIn.ClipDistance);
                }
                posVar = context.Variable(context.TypePointer(StorageClass.Output, context.TypeArray(perVertex, U((uint)mesh.MaxVertices))), StorageClass.Output);
                context.Name(posVar, "mesh_position");
                context.AddGlobalVariable(posVar);
                io.Add(posVar);

                foreach (int g in mesh.VertexLocations)
                {
                    SpvInstruction v = context.Variable(context.TypePointer(StorageClass.Output, context.TypeArray(tVec4, U((uint)mesh.MaxVertices))), StorageClass.Output);
                    context.Decorate(v, Decoration.Location, (SpvLiteralInteger)g);
                    context.Name(v, $"mesh_out{g}");
                    context.AddGlobalVariable(v);
                    generics[g] = v;
                    io.Add(v);
                }

                foreach (int g in mesh.PrimitiveLocations)
                {
                    SpvInstruction v = context.Variable(context.TypePointer(StorageClass.Output, context.TypeArray(tVec4, U((uint)mesh.MaxPrimitives))), StorageClass.Output);
                    context.Decorate(v, Decoration.Location, (SpvLiteralInteger)g);
                    context.Decorate(v, Decoration.PerPrimitiveEXT);
                    context.Name(v, $"mesh_prim{g}");
                    context.AddGlobalVariable(v);
                    primGenerics[g] = v;
                    io.Add(v);
                }

                if (mesh.PrimitivePlanes.Contains(MeshShaderInfo.PrimitiveIdPlane))
                {
                    primIdVar = context.Variable(context.TypePointer(StorageClass.Output, context.TypeArray(context.TypeS32(), U((uint)mesh.MaxPrimitives))), StorageClass.Output);
                    context.Decorate(primIdVar, Decoration.BuiltIn, (SpvLiteralInteger)BuiltIn.PrimitiveId);
                    context.Decorate(primIdVar, Decoration.PerPrimitiveEXT);
                    context.Name(primIdVar, "mesh_primitive_id");
                    context.AddGlobalVariable(primIdVar);
                    io.Add(primIdVar);
                }

                idxVar = context.Variable(context.TypePointer(StorageClass.Output, context.TypeArray(points ? tU32 : tUVec3, U((uint)mesh.MaxPrimitives))), StorageClass.Output);
                context.Decorate(idxVar, Decoration.BuiltIn, (SpvLiteralInteger)(points ? BuiltIn.PrimitivePointIndicesEXT : BuiltIn.PrimitiveTriangleIndicesEXT));
                context.AddGlobalVariable(idxVar);
                io.Add(idxVar);

                if (points || viewportMask || nCull != 0)
                {
                    cullVar = context.Variable(context.TypePointer(StorageClass.Output, context.TypeArray(tBool, U((uint)mesh.MaxPrimitives))), StorageClass.Output);
                    context.Decorate(cullVar, Decoration.BuiltIn, (SpvLiteralInteger)BuiltIn.CullPrimitiveEXT);
                    context.Decorate(cullVar, Decoration.PerPrimitiveEXT);
                    context.AddGlobalVariable(cullVar);
                    io.Add(cullVar);
                }
            }

            SpvInstruction glDepth = null;
            if (mesh.IsMesh && mesh.GlDepthSpecId >= 0)
            {
                glDepth = context.DeclareSpecConstantFalse(tBool);
                context.Decorate(glDepth, Decoration.SpecId, (SpvLiteralInteger)mesh.GlDepthSpecId);
                context.Name(glDepth, "dm_gl_depth");
            }

            // The GL depth rewrite reads z and w back, which a mesh program cannot do with its outputs (VUID-StandaloneSpirv-MeshEXT-07107): their plane stores
            // also go to a workgroup copy, z then w of each vertex, starting as (0, 1)
            SpvInstruction zw = null;
            if (glDepth != null && mesh.Planes.Contains(2) && mesh.Planes.Contains(3))
            {
                zw = context.Variable(context.TypePointer(StorageClass.Workgroup, context.TypeArray(tU32, U((uint)mesh.MaxVertices * 2))), StorageClass.Workgroup);
                context.Name(zw, "mesh_position_zw");
                context.AddGlobalVariable(zw);
            }

            // The cull distances (the epilogue tests them per primitive): their plane stores go to a workgroup copy, slot n of vertex v at v x cull slots + n, starting as 0.
            // With the viewport mask too, the mask's stores go to a workgroup copy (one word per primitive, starting as 1) that the epilogue joins with the distances
            SpvInstruction cullDist = null, maskWg = null;
            if (nCull != 0)
            {
                cullDist = context.Variable(context.TypePointer(StorageClass.Workgroup, context.TypeArray(tU32, U((uint)(mesh.MaxVertices * nCull)))), StorageClass.Workgroup);
                context.Name(cullDist, "mesh_cull_distance");
                context.AddGlobalVariable(cullDist);
                if (viewportMask)
                {
                    maskWg = context.Variable(context.TypePointer(StorageClass.Workgroup, context.TypeArray(tU32, U((uint)mesh.MaxPrimitives))), StorageClass.Workgroup);
                    context.Name(maskWg, "mesh_viewport_mask");
                    context.AddGlobalVariable(maskWg);
                }
            }

            (_, SpvInstruction body) = context.GetFunction(0);
            SpvInstruction wrapper = context.Function(tVoid, FunctionControlMask.MaskNone, context.TypeFunction(tVoid, false));
            context.Name(wrapper, "main");
            context.AddFunction(wrapper);
            context.AddLabel(context.Label());

            void Barrier() => context.ControlBarrier(U((uint)Scope.Workgroup), U((uint)Scope.Workgroup), U((uint)(MemorySemanticsMask.AcquireRelease | MemorySemanticsMask.WorkgroupMemory)));

            void Guarded(SpvInstruction cond, Action then)
            {
                SpvInstruction thenLabel = context.Label(), mergeLabel = context.Label();
                context.SelectionMerge(mergeLabel, SelectionControlMask.MaskNone);
                context.BranchConditional(cond, thenLabel, mergeLabel);
                context.AddLabel(thenLabel);
                then();
                context.Branch(mergeLabel);
                context.AddLabel(mergeLabel);
            }

            // Each invocation takes elements lid, lid + threads, ... below count (unrolled: count / threads is at most 256)
            void ForEach(SpvInstruction lidValue, int count, Action<SpvInstruction> then)
            {
                for (uint k = 0; k * threads < count; k++)
                {
                    SpvInstruction t = k == 0 ? lidValue : context.IAdd(tU32, lidValue, U(k * threads));
                    if ((k + 1) * threads <= count)
                    {
                        then(t);
                    }
                    else
                    {
                        Guarded(context.ULessThan(tBool, t, U((uint)count)), () => then(t));
                    }
                }
            }

            SpvInstruction lid = context.Load(tU32, lidVar);
            SpvInstruction first = context.IEqual(tBool, lid, U(0));
            SpvInstruction init = context.ConstantComposite(tVec4, context.Constant(tF32, 0f), context.Constant(tF32, 0f), context.Constant(tF32, 0f), context.Constant(tF32, 1f));

            if (mesh.IsTask)
            {
                Guarded(first, () => context.Store(context.AccessChain(pPayload, payload, U(1)), U(0)));
            }
            else
            {
                context.SetMeshOutputsEXT(U((uint)mesh.MaxVertices), U((uint)mesh.MaxPrimitives));

                SpvInstruction prims = context.SharedMemories[mesh.PrimitiveMemoryId];
                Guarded(first, () => context.Store(context.AccessChain(pWg, prims, U(3)), U(0)));

                // Outputs start as (0, 0, 0, 1), as an unwritten component reads on the hardware (vk_android_spv.init_outputs gives a vertex shader's the same): the
                // position and the generic locations whose components the planes do not all name, and every per-primitive location
                bool posFull = Enumerable.Range(0, 4).All(c => mesh.Planes.Contains(c));
                List<SpvInstruction> vertexInit = generics.Where(kv => !Enumerable.Range(0, 4).All(c => mesh.Planes.Contains(4 + 4 * kv.Key + c))).Select(kv => kv.Value).ToList();
                if (vertexInit.Count != 0 || !posFull || nClip + nCull != 0)
                {
                    ForEach(lid, mesh.MaxVertices, v =>
                    {
                        if (!posFull)
                        {
                            context.Store(context.AccessChain(pOutVec4, posVar, v, U(0)), init);
                        }

                        foreach (SpvInstruction g in vertexInit)
                        {
                            context.Store(context.AccessChain(pOutVec4, g, v), init);
                        }

                        // The distances start as 0: a vertex whose distance the program does not write is neither clipped nor culled
                        for (int n = 0; n < nClip; n++)
                        {
                            context.Store(context.AccessChain(pOutF32, posVar, v, U((uint)clipMember), U((uint)n)), context.Constant(tF32, 0f));
                        }

                        for (int n = 0; n < nCull; n++)
                        {
                            context.Store(context.AccessChain(pWg, cullDist, n == 0 && nCull == 1 ? v : context.IAdd(tU32, context.IMul(tU32, v, U((uint)nCull)), U((uint)n))), U(0));
                        }
                    });
                }

                if (zw != null)
                {
                    ForEach(lid, mesh.MaxVertices, v =>
                    {
                        SpvInstruction e = context.IMul(tU32, v, U(2));
                        context.Store(context.AccessChain(pWg, zw, e), U(0));
                        context.Store(context.AccessChain(pWg, zw, context.IAdd(tU32, e, U(1))), U(0x3f800000));
                    });
                }

                if (primGenerics.Count != 0 || primIdVar != null || viewportMask)
                {
                    ForEach(lid, mesh.MaxPrimitives, t =>
                    {
                        foreach (SpvInstruction g in primGenerics.Values)
                        {
                            context.Store(context.AccessChain(pOutVec4, g, t), init);
                        }

                        if (primIdVar != null)   // a primitive whose ID the program does not write reads 0, not an undefined value
                        {
                            context.Store(context.AccessChain(context.TypePointer(StorageClass.Output, context.TypeS32()), primIdVar, t), context.Constant(context.TypeS32(), 0));
                        }

                        if (viewportMask && maskWg == null)   // a primitive whose mask the program does not write is drawn (NAK's default mask is 1)
                        {
                            context.Store(context.AccessChain(context.TypePointer(StorageClass.Output, tBool), cullVar, t), context.ConstantFalse(tBool));
                        }
                        else if (maskWg != null)
                        {
                            context.Store(context.AccessChain(pWg, maskWg, t), U(1));
                        }
                    });
                }
            }

            Barrier();
            context.FunctionCall(tVoid, body);
            Barrier();

            if (mesh.IsTask)
            {
                SpvInstruction count = context.Load(tU32, context.AccessChain(pPayload, payload, U(1)));
                count = context.Select(tU32, context.ULessThan(tBool, count, U(MaxMeshWorkgroups)), count, U(MaxMeshWorkgroups));
                context.EmitMeshTasksEXT(count, U(1), U(1), payload);
            }
            else
            {
                SpvInstruction prims = context.SharedMemories[mesh.PrimitiveMemoryId];
                SpvInstruction primCount = context.Load(tU32, context.AccessChain(pWg, prims, U(3)));
                SpvInstruction pOutUVec3 = context.TypePointer(StorageClass.Output, tUVec3);
                SpvInstruction lastVertex = U((uint)mesh.MaxVertices - 1);

                SpvInstruction Index(SpvInstruction word)
                {
                    SpvInstruction w = context.BitwiseAnd(tU32, word, U((uint)mesh.PrimitiveWords - 1));
                    SpvInstruction b = context.Load(tU32, context.AccessChain(pWg, prims, w));
                    return context.Select(tU32, context.ULessThan(tBool, b, U((uint)mesh.MaxVertices)), b, lastVertex);
                }

                // Culled by its cull distances: one slot negative (FOrdLessThan, so -0.0 and NaN are not) at every one of the corners
                SpvInstruction DistanceCulled(SpvInstruction[] corners)
                {
                    SpvInstruction culled = null;
                    for (int n = 0; n < nCull; n++)
                    {
                        SpvInstruction all = null;
                        foreach (SpvInstruction c in corners)
                        {
                            SpvInstruction e = nCull == 1 ? c : context.IAdd(tU32, context.IMul(tU32, c, U((uint)nCull)), U((uint)n));
                            SpvInstruction neg = context.FOrdLessThan(tBool, context.Bitcast(tF32, context.Load(tU32, context.AccessChain(pWg, cullDist, e))), context.Constant(tF32, 0f));
                            all = all == null ? neg : context.LogicalAnd(tBool, all, neg);
                        }

                        culled = culled == null ? all : context.LogicalOr(tBool, culled, all);
                    }

                    return culled;
                }

                ForEach(lid, mesh.MaxPrimitives, t =>
                {
                    if (points)
                    {
                        // One index byte per point at 4 + t (Zelda's 2582bd7ea6490d33); the points past the count are culled
                        SpvInstruction live = context.ULessThan(tBool, t, primCount);
                        SpvInstruction point = context.Select(tU32, live, Index(context.IAdd(tU32, t, U(4))), U(0));
                        context.Store(context.AccessChain(context.TypePointer(StorageClass.Output, tU32), idxVar, t), point);
                        if (nCull == 0)
                        {
                            context.Store(context.AccessChain(context.TypePointer(StorageClass.Output, tBool), cullVar, t), context.LogicalNot(tBool, live));
                            return;
                        }

                        SpvInstruction dead = context.LogicalOr(tBool, context.LogicalNot(tBool, live), DistanceCulled(new[] { point }));
                        context.Store(context.AccessChain(context.TypePointer(StorageClass.Output, tBool), cullVar, t), dead);
                        return;
                    }

                    SpvInstruction a = context.IAdd(tU32, context.IMul(tU32, t, U(3)), U(4));
                    SpvInstruction i0 = Index(a), i1 = Index(context.IAdd(tU32, a, U(1))), i2 = Index(context.IAdd(tU32, a, U(2)));
                    SpvInstruction tri = context.CompositeConstruct(tUVec3, i0, i1, i2);
                    tri = context.Select(tUVec3, context.ULessThan(tBool, t, primCount), tri, context.ConstantComposite(tUVec3, U(0), U(0), U(0)));
                    context.Store(context.AccessChain(pOutUVec3, idxVar, t), tri);
                    if (nCull != 0)   // (past the count the triangle is degenerate whatever the flag)
                    {
                        SpvInstruction culled = DistanceCulled(new[] { i0, i1, i2 });
                        if (maskWg != null)
                        {
                            culled = context.LogicalOr(tBool, culled, context.IEqual(tBool, context.BitwiseAnd(tU32, context.Load(tU32, context.AccessChain(pWg, maskWg, t)), U(1)), U(0)));
                        }

                        context.Store(context.AccessChain(context.TypePointer(StorageClass.Output, tBool), cullVar, t), culled);
                    }
                });

                // The GL depth convention (vk_android_spv.gl_depth's arithmetic for a vertex shader): z' = fma(z, 0.5, w * 0.5) when the constant is true
                if (zw != null)
                {
                    SpvInstruction half = context.Constant(tF32, 0.5f);
                    ForEach(lid, mesh.MaxVertices, v =>
                    {
                        SpvInstruction e = context.IMul(tU32, v, U(2));
                        SpvInstruction z = context.Bitcast(tF32, context.Load(tU32, context.AccessChain(pWg, zw, e)));
                        SpvInstruction w = context.Bitcast(tF32, context.Load(tU32, context.AccessChain(pWg, zw, context.IAdd(tU32, e, U(1)))));
                        context.Store(context.AccessChain(pOutF32, posVar, v, U(0), U(2)), context.Select(tF32, glDepth, context.GlslFma(tF32, z, half, context.FMul(tF32, w, half)), z));
                    });
                }

                context.Return();
            }

            context.FunctionEnd();

            // The plane stores (MeshShaderInfo), straight into the outputs: word w below the per-primitive base is vertex (w / chunk) x 32 + w % 32, plane (w % chunk) / 32
            // (chunk = 32 x planes); above it the same for the primitives and their values. Words outside both, and planes of no output, are dropped
            if (mesh.IsMesh && context.HasMeshPlaneStore)
            {
                SpvInstruction store = context.MeshPlaneStore;
                context.Name(store, "mesh_plane_store");
                context.AddFunction(store);
                SpvInstruction word = context.FunctionParameter(tU32), value = context.FunctionParameter(tU32);
                context.AddLabel(context.Label());
                SpvInstruction f = context.Bitcast(tF32, value);

                void Scatter(SpvInstruction w, int chunkWords, int count, int[] planes, Action<SpvInstruction, int> target)
                {
                    if (chunkWords == 0)
                    {
                        return;
                    }

                    SpvInstruction rem = context.UMod(tU32, w, U((uint)chunkWords));
                    SpvInstruction plane = context.ShiftRightLogical(tU32, rem, U(5));
                    SpvInstruction index = context.IAdd(tU32, context.IMul(tU32, context.UDiv(tU32, w, U((uint)chunkWords)), U(32)), context.BitwiseAnd(tU32, rem, U(31)));
                    Guarded(context.ULessThan(tBool, index, U((uint)count)), () =>
                    {
                        for (int n = 0; n < planes.Length; n++)
                        {
                            int p = n;
                            Guarded(context.IEqual(tBool, plane, U((uint)p)), () => target(index, planes[p]));
                        }
                    });
                }

                SpvInstruction isVertex = context.ULessThan(tBool, word, U((uint)mesh.PrimitiveBaseWord));
                Guarded(isVertex, () => Scatter(word, mesh.VertexChunkWords, mesh.MaxVertices, mesh.Planes, (v, plane) =>
                {
                    if (plane >= MeshShaderInfo.CullDistancePlane)   // (no output: the epilogue's test reads the copy)
                    {
                        int n = Array.IndexOf(mesh.CullSlots, plane - MeshShaderInfo.CullDistancePlane);
                        context.Store(context.AccessChain(pWg, cullDist, nCull == 1 ? v : context.IAdd(tU32, context.IMul(tU32, v, U((uint)nCull)), U((uint)n))), value);
                        return;
                    }

                    context.Store(plane == MeshShaderInfo.PointSizePlane
                        ? context.AccessChain(pOutF32, posVar, v, U(1))
                        : plane >= MeshShaderInfo.ClipDistancePlane
                        ? context.AccessChain(pOutF32, posVar, v, U((uint)clipMember), U((uint)Array.IndexOf(mesh.ClipSlots, plane - MeshShaderInfo.ClipDistancePlane)))
                        : plane < 4
                        ? context.AccessChain(pOutF32, posVar, v, U(0), U((uint)plane))
                        : context.AccessChain(pOutF32, generics[(plane - 4) >> 2], v, U((uint)(plane & 3))), f);

                    if (zw != null && plane is 2 or 3)
                    {
                        context.Store(context.AccessChain(pWg, zw, context.IAdd(tU32, context.IMul(tU32, v, U(2)), U((uint)plane - 2))), value);
                    }
                }));
                if (mesh.PrimitivePlanes.Length != 0)
                {
                    Guarded(context.LogicalNot(tBool, isVertex), () => Scatter(context.ISub(tU32, word, U((uint)mesh.PrimitiveBaseWord)), mesh.PrimitiveChunkWords, mesh.MaxPrimitives,
                        mesh.PrimitivePlanes, (t, plane) =>
                        {
                            if (plane == MeshShaderInfo.PrimitiveIdPlane)
                            {
                                context.Store(context.AccessChain(context.TypePointer(StorageClass.Output, context.TypeS32()), primIdVar, t), context.Bitcast(context.TypeS32(), value));
                            }
                            else if (plane == MeshShaderInfo.ViewportMaskPlane && maskWg != null)   // (with cull distances: the epilogue joins the two)
                            {
                                context.Store(context.AccessChain(pWg, maskWg, t), value);
                            }
                            else if (plane == MeshShaderInfo.ViewportMaskPlane)   // not drawn in viewport 0, the only one the host draws: culled
                            {
                                context.Store(context.AccessChain(context.TypePointer(StorageClass.Output, tBool), cullVar, t), context.IEqual(tBool, context.BitwiseAnd(tU32, value, U(1)), U(0)));
                            }
                            else if (plane != MeshShaderInfo.NoOutput)
                            {
                                context.Store(context.AccessChain(pOutF32, primGenerics[(plane - 4) >> 2], t, U((uint)(plane & 3))), f);
                            }
                        }));
                }

                context.Return();
                context.FunctionEnd();
            }

            foreach (SpvInstruction global in context.GlobalVariables)   // SPIR-V 1.4: every global, not only the inputs and outputs
            {
                if (!io.Contains(global))
                {
                    io.Add(global);
                }
            }

            context.AddEntryPoint(mesh.IsTask ? ExecutionModel.TaskEXT : ExecutionModel.MeshEXT, wrapper, "main", io.ToArray());
            context.AddExecutionMode(wrapper, ExecutionMode.LocalSize,
                (SpvLiteralInteger)context.Definitions.ComputeLocalSizeX, (SpvLiteralInteger)context.Definitions.ComputeLocalSizeY, (SpvLiteralInteger)context.Definitions.ComputeLocalSizeZ);

            if (mesh.IsMesh)
            {
                context.AddExecutionMode(wrapper, ExecutionMode.OutputVertices, (SpvLiteralInteger)mesh.MaxVertices);
                context.AddExecutionMode(wrapper, ExecutionMode.OutputPrimitivesEXT, (SpvLiteralInteger)mesh.MaxPrimitives);
                context.AddExecutionMode(wrapper, points ? ExecutionMode.OutputPoints : ExecutionMode.OutputTrianglesEXT);
            }
        }
    }
}
