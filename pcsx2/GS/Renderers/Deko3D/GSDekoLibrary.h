/* SPDX-License-Identifier: LGPL-3.0+ */
#ifndef GS_DEKO_LIBRARY_H
#define GS_DEKO_LIBRARY_H

/* deko3d, the Switch 2's drako3d: the frontend's copy of it. Its state is
 * the library's own, the GPU's connection among it, so the core draws on
 * the frontend's device with the very library that made it. Every function
 * of it the renderer calls is in this list, and weak: a core links without
 * the library, and loads with a frontend that has none
 * (gs_dk_have_library). */

#include <libretro_deko3d.h>

#define GS_DK_LIBRARY(F) \
	F(dkCmdBufAddMemory) F(dkCmdBufBarrier) F(dkCmdBufBindBlendStates) F(dkCmdBufBindColorState) \
	F(dkCmdBufBindColorWriteState) F(dkCmdBufBindDepthStencilState) F(dkCmdBufBindIdxBuffer) \
	F(dkCmdBufBindImageDescriptorSet) F(dkCmdBufBindMultisampleState) F(dkCmdBufBindRasterizerState) \
	F(dkCmdBufBindRenderTargets) F(dkCmdBufBindSamplerDescriptorSet) F(dkCmdBufBindShaders) \
	F(dkCmdBufBindStorageBuffers) F(dkCmdBufBindTextures) F(dkCmdBufBindUniformBuffers) \
	F(dkCmdBufBindVtxAttribState) F(dkCmdBufBindVtxBufferState) F(dkCmdBufBindVtxBuffers) F(dkCmdBufBlitImage) \
	F(dkCmdBufClear) F(dkCmdBufClearColor) F(dkCmdBufClearDepthStencil) F(dkCmdBufCopyBufferToImage) \
	F(dkCmdBufCopyImage) F(dkCmdBufCopyImageToBuffer) F(dkCmdBufCreate) F(dkCmdBufDestroy) F(dkCmdBufDraw) \
	F(dkCmdBufDrawIndexed) F(dkCmdBufFinishList) F(dkCmdBufReplayCmds) F(dkCmdBufSetBlendConst) F(dkCmdBufSetLineWidth) \
	F(dkCmdBufSetPrimitiveRestart) F(dkCmdBufSetScissors) F(dkCmdBufSetStencil) F(dkCmdBufSetViewportSwizzles) \
	F(dkCmdBufSetViewports) \
	F(dkFenceWait) F(dkImageDescriptorInitialize) F(dkImageInitialize) F(dkImageLayoutGetAlignment) \
	F(dkImageLayoutGetSize) F(dkImageLayoutInitialize) F(dkMemBlockCreate) F(dkMemBlockDestroy) \
	F(dkMemBlockGetCpuAddr) F(dkMemBlockGetGpuAddr) F(dkQueueCreate) F(dkQueueDestroy) F(dkQueueFlush) \
	F(dkQueueIsInErrorState) F(dkQueueSignalFence) F(dkQueueSubmitCommands) F(dkQueueWaitIdle) \
	F(dkSamplerDescriptorInitialize) F(dkShaderInitialize) F(dkShaderIsValid)

#pragma weak dkCmdBufAddMemory
#pragma weak dkCmdBufBarrier
#pragma weak dkCmdBufBindBlendStates
#pragma weak dkCmdBufBindColorState
#pragma weak dkCmdBufBindColorWriteState
#pragma weak dkCmdBufBindDepthStencilState
#pragma weak dkCmdBufBindIdxBuffer
#pragma weak dkCmdBufBindImageDescriptorSet
#pragma weak dkCmdBufBindMultisampleState
#pragma weak dkCmdBufBindRasterizerState
#pragma weak dkCmdBufBindRenderTargets
#pragma weak dkCmdBufBindSamplerDescriptorSet
#pragma weak dkCmdBufBindShaders
#pragma weak dkCmdBufBindStorageBuffers
#pragma weak dkCmdBufBindTextures
#pragma weak dkCmdBufBindUniformBuffers
#pragma weak dkCmdBufBindVtxAttribState
#pragma weak dkCmdBufBindVtxBufferState
#pragma weak dkCmdBufBindVtxBuffers
#pragma weak dkCmdBufBlitImage
#pragma weak dkCmdBufClear
#pragma weak dkCmdBufClearColor
#pragma weak dkCmdBufClearDepthStencil
#pragma weak dkCmdBufCopyBufferToImage
#pragma weak dkCmdBufCopyImage
#pragma weak dkCmdBufCopyImageToBuffer
#pragma weak dkCmdBufCreate
#pragma weak dkCmdBufDestroy
#pragma weak dkCmdBufDraw
#pragma weak dkCmdBufDrawIndexed
#pragma weak dkCmdBufFinishList
#pragma weak dkCmdBufReplayCmds
#pragma weak dkCmdBufSetBlendConst
#pragma weak dkCmdBufSetLineWidth
#pragma weak dkCmdBufSetPrimitiveRestart
#pragma weak dkCmdBufSetScissors
#pragma weak dkCmdBufSetStencil
#pragma weak dkCmdBufSetViewportSwizzles
#pragma weak dkCmdBufSetViewports
#pragma weak dkFenceWait
#pragma weak dkImageDescriptorInitialize
#pragma weak dkImageInitialize
#pragma weak dkImageLayoutGetAlignment
#pragma weak dkImageLayoutGetSize
#pragma weak dkImageLayoutInitialize
#pragma weak dkMemBlockCreate
#pragma weak dkMemBlockDestroy
#pragma weak dkMemBlockGetCpuAddr
#pragma weak dkMemBlockGetGpuAddr
#pragma weak dkQueueCreate
#pragma weak dkQueueDestroy
#pragma weak dkQueueFlush
#pragma weak dkQueueIsInErrorState
#pragma weak dkQueueSignalFence
#pragma weak dkQueueSubmitCommands
#pragma weak dkQueueWaitIdle
#pragma weak dkSamplerDescriptorInitialize
#pragma weak dkShaderInitialize
#pragma weak dkShaderIsValid

#endif
