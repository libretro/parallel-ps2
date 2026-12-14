/* Shared-struct layout lane.
 *
 * data_structures.h is compiled twice: once here as C++, once as GLSL into
 * the shader bank. The bank ships precompiled, so a C++-side change to these
 * structs that moves a field by even a byte corrupts every draw with no
 * compile error anywhere. Every size and offset the GPU side depends on is
 * pinned here.
 */
#include "common.h"
#include <cstdio>
#include <cstddef>
using namespace ParallelGS;

#define PIN(T, n)        static_assert(sizeof(T) == (n), #T " size moved")
#define PINA(T, n)       static_assert(alignof(T) == (n), #T " alignment moved")
#define PINF(T, f, n)    static_assert(offsetof(T, f) == (n), #T "." #f " moved")

#include "pgs_layout_pins.h"

int main(void)
{
	/* Print them too, so a change shows the numbers rather than only a
	 * static_assert line. */
	printf("VertexPosition      %2zu  pos %zu z %zu padding %zu\n",
	       sizeof(VertexPosition), offsetof(VertexPosition, pos),
	       offsetof(VertexPosition, z), offsetof(VertexPosition, padding));
	printf("VertexAttribute     %2zu  st %zu q %zu rgba %zu fog %zu uv %zu\n",
	       sizeof(VertexAttribute), offsetof(VertexAttribute, st),
	       offsetof(VertexAttribute, q), offsetof(VertexAttribute, rgba),
	       offsetof(VertexAttribute, fog), offsetof(VertexAttribute, uv));
	printf("PrimitiveAttribute  %2zu  bb %zu state %zu tex %zu tex2 %zu alpha %zu fbmsk %zu fogcol %zu\n",
	       sizeof(PrimitiveAttribute), offsetof(PrimitiveAttribute, bb),
	       offsetof(PrimitiveAttribute, state), offsetof(PrimitiveAttribute, tex),
	       offsetof(PrimitiveAttribute, tex2), offsetof(PrimitiveAttribute, alpha),
	       offsetof(PrimitiveAttribute, fbmsk), offsetof(PrimitiveAttribute, fogcol));
	printf("PrimitiveSetup      %2zu  TransformedAttributes %2zu  StateVector %2zu\n",
	       sizeof(PrimitiveSetup), sizeof(TransformedAttributes), sizeof(StateVector));
	printf("CLUTDescriptor      %2zu  csm2_x_bias %zu csm1_mask %zu csm2_x_offsets %zu\n",
	       sizeof(CLUTDescriptor), offsetof(CLUTDescriptor, csm2_x_bias),
	       offsetof(CLUTDescriptor, csm1_mask), offsetof(CLUTDescriptor, csm2_x_offsets));
	printf("PASS: shared struct layout\n");
	return 0;
}
