/* A screen-space derivative of S/Q cannot move a sample exactly when Q
 * varies. This fixture crosses distinct 512-wide atlas texels, as the
 * RR5 car materials do; affine coordinates retain the exact shift. */
#include <assert.h>
#include <math.h>
#include "GSSampleMap.h"
int main(void)
{
	double fragment, native, q, projected, derivative, approximate, exact;
	fragment = 7.5; native = 0.5; q = fragment+0.5;
	projected = 512.0/q; derivative = -512.0/(q*q);
	approximate = projected+derivative*(native-fragment);
	exact = 512.0/(native+0.5);
	assert(fabs(exact-approximate)>300.0);
	assert(!gs_sample_map_affine(0, 0, 0));
	assert(gs_sample_map_affine(1, 0, 0));
	assert(gs_sample_map_affine(0, 1, 0));
	assert(gs_sample_map_affine(0, 0, 1));
	/* Constant Q makes the same derivative shift exact. */
	projected = (11.0+3.0*fragment)/8.0; derivative = 3.0/8.0;
	approximate = projected+derivative*(native-fragment);
	exact = (11.0+3.0*native)/8.0;
	assert(fabs(exact-approximate)<1e-12);
	return 0;
}
