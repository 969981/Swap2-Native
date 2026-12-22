using Ryujinx.Graphics.Shader.IntermediateRepresentation;
using Ryujinx.Graphics.Shader.Translation.Optimizations;
using System.Collections.Generic;
using static Ryujinx.Graphics.Shader.IntermediateRepresentation.OperandHelper;

namespace Ryujinx.Graphics.Shader.Translation.Transforms
{
    class ShufflePass : ITransformPass
    {
        public static bool IsEnabled(IGpuAccessor gpuAccessor, ShaderStage stage, TargetLanguage targetLanguage, FeatureFlags usedFeatures)
        {
            return usedFeatures.HasFlag(FeatureFlags.Shuffle);
        }

        public static LinkedListNode<INode> RunPass(TransformContext context, LinkedListNode<INode> node)
        {
            Operation operation = (Operation)node.Value;

            HelperFunctionName functionName = operation.Inst switch
            {
                Instruction.Shuffle => HelperFunctionName.Shuffle,
                Instruction.ShuffleDown => HelperFunctionName.ShuffleDown,
                Instruction.ShuffleUp => HelperFunctionName.ShuffleUp,
                Instruction.ShuffleXor => HelperFunctionName.ShuffleXor,
                _ => HelperFunctionName.Invalid,
            };

            if (functionName == HelperFunctionName.Invalid || operation.SourcesCount != 3 || operation.DestsCount != 2)
            {
                return node;
            }

            Operand result = operation.GetDest(0);
            Operand valid = operation.GetDest(1);
            Operand value = operation.GetSource(0);
            Operand index = operation.GetSource(1);
            Operand mask = operation.GetSource(2);

            // nxnative: a constant lane inside the quad. With segment mask 0x1C and clamp & 3 == 3 the last valid lane is (lane & 0x1C) | 3, so IDX by 0-3 is
            // QuadBroadcast(value, lane) and BFLY by 1-3 is QuadSwap(value, lane - 1), valid in every lane (upstream nxnative 11c9ed57). Not in task and mesh
            // programs (compute here), where the device may have no quad operations
            if (context.TargetLanguage == TargetLanguage.Spirv &&
                (context.Stage == ShaderStage.Fragment || context.Stage == ShaderStage.Compute) &&
                context.GpuAccessor.QueryMeshShaderLayout() == null &&
                index.Type == OperandType.Constant &&
                mask.Type == OperandType.Constant &&
                ((mask.Value >> 8) & 0x1f) == 0x1c && (mask.Value & 3) == 3)
            {
                int lane = index.Value;
                Operation quad = operation.Inst switch
                {
                    Instruction.Shuffle when lane is >= 0 and <= 3 => new Operation(Instruction.QuadBroadcast, result, value, Const(lane)),
                    Instruction.ShuffleXor when lane is >= 1 and <= 3 => new Operation(Instruction.QuadSwap, result, value, Const(lane - 1)),
                    _ => null,
                };

                if (quad != null)
                {
                    operation.Dest = null;

                    LinkedListNode<INode> quadNode = node.List.AddBefore(node, quad);

                    if (valid.UseOps.Count != 0)
                    {
                        quadNode = node.List.AddBefore(node, new Operation(Instruction.Copy, valid, Const(IrConsts.True)));
                    }

                    Utils.DeleteNode(node, operation);

                    return quadNode;
                }
            }

            int functionId = context.Hfm.GetOrCreateShuffleFunctionId(functionName, context.GpuAccessor.QueryHostSubgroupSize());

            operation.Dest = null;

            Operand[] callArgs = [Const(functionId), value, index, mask, valid];

            LinkedListNode<INode> newNode = node.List.AddBefore(node, new Operation(Instruction.Call, 0, result, callArgs));

            Utils.DeleteNode(node, operation);

            return newNode;
        }
    }
}
