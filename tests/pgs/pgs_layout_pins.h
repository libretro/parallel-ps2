/* The shared structs' layout, pinned: every size and offset the GPU side
 * depends on, as the shader bank was compiled against them. Included by
 * pgs_layout_check.cpp (C++) and pgs_layout_check_c.c (C89), each with
 * its own PIN, PINA and PINF, so the core's C and C++ views of
 * data_structures.h are held to the same numbers. */
PIN(VertexPosition, 16);   PINA(VertexPosition, 4);
PINF(VertexPosition, pos, 0);
PINF(VertexPosition, z, 8);
PINF(VertexPosition, padding, 12);

PIN(VertexAttribute, 24);  PINA(VertexAttribute, 4);
PINF(VertexAttribute, st, 0);
PINF(VertexAttribute, q, 8);
PINF(VertexAttribute, rgba, 12);
PINF(VertexAttribute, fog, 16);
PINF(VertexAttribute, uv, 20);

PIN(PrimitiveAttribute, 32); PINA(PrimitiveAttribute, 4);
PINF(PrimitiveAttribute, bb, 0);
PINF(PrimitiveAttribute, state, 8);
PINF(PrimitiveAttribute, tex, 12);
PINF(PrimitiveAttribute, tex2, 16);
PINF(PrimitiveAttribute, alpha, 20);
PINF(PrimitiveAttribute, fbmsk, 24);
PINF(PrimitiveAttribute, fogcol, 28);

PIN(PrimitiveSetup, 80);
PINF(PrimitiveSetup, a, 0);
PINF(PrimitiveSetup, inv_area, 12);
PINF(PrimitiveSetup, b, 16);
PINF(PrimitiveSetup, error_i, 28);
PINF(PrimitiveSetup, c, 32);
PINF(PrimitiveSetup, error_j, 44);
PINF(PrimitiveSetup, bb, 48);
PINF(PrimitiveSetup, z, 64);

PIN(TransformedAttributes, 64);
PINF(TransformedAttributes, stqf0, 0);
PINF(TransformedAttributes, stqf1, 16);
PINF(TransformedAttributes, stqf2, 32);
PINF(TransformedAttributes, rgba0, 48);

PIN(StateVector, 16);
PINF(StateVector, combiner, 0);
PINF(StateVector, blend_mode, 4);
PINF(StateVector, dimx, 8);

/* An array of these is a std140 uniform block: the uvec4 starts on 16
 * bytes and the size is a multiple of 16, which is the array stride. */
PIN(CLUTDescriptor, 64);
PINF(CLUTDescriptor, csm2_x_bias, 32);
PINF(CLUTDescriptor, csm1_mask, 40);
PINF(CLUTDescriptor, csm2_x_offsets, 48);
