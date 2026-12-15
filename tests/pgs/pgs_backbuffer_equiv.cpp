/* pgs_backbuffer.c against GSInterface::promote_render_pass_to_backbuffer
 * as it was (pgs_backbuffer_reference.hpp, from git), on random render
 * passes: instances of textured sprites from one texture or several,
 * mixed with triangles, untextured state, feedback indices and mipmapped
 * textures; UV sprites and STQ ones, Q of zero, infinity or NaN among
 * them; regions near the field heights' snapping and past the texture's
 * edges. Every instance with a primitive must promote the same region of
 * the same texture, or nothing, as before (an instance with none drew
 * nothing and is skipped now; before, it read a texture at UINT32_MAX),
 * with regions reaching left of or above the texture clamped to it again
 * (the reference has that clamp restored). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "pgs_backbuffer_reference.hpp"
#include "pgs_backbuffer.h"

using namespace RefBackbuffer;

static uint64_t s_rng = 0x9b05688c2b3e6c1full;
static uint32_t rnd(void)
{
	s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17;
	return (uint32_t)(s_rng >> 16);
}
static uint32_t rnd_n(uint32_t n) { return n ? rnd() % n : 0; }
static float rnd_f(float lo, float hi) { return lo + (hi - lo) * (float)(rnd() & 0xffffff) / 16777216.0f; }

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)atoi(argv[1]) : 200000;
	unsigned fails = 0, promoted = 0, instances = 0;
	enum { MAX_PRIMS = 24, MAX_TEX = 4 };
	static PrimitiveAttribute prims[MAX_PRIMS];
	static VertexAttribute attrs[3 * MAX_PRIMS];
	Vulkan::ImageView views[MAX_TEX];
	TextureInfo tex[MAX_TEX];

	for (unsigned it = 0; it < n; it++)
	{
		Interface o;
		RenderPass rp = {};
		rp.num_instances = 1 + rnd_n(4);
		for (unsigned i = 0; i < rp.num_instances; i++)
			rp.instances[i].fb.frame.bits = i;
		rp.num_textures = 1 + rnd_n(MAX_TEX);
		for (unsigned t = 0; t < MAX_TEX; t++)
		{
			static const uint32_t sizes[] = { 64, 256, 448, 480, 512, 640, 1024 };
			views[t].image.width = sizes[rnd_n(7)];
			views[t].image.height = sizes[rnd_n(7)];
			views[t].image.info.levels = rnd_n(6) ? 1 : 2 + rnd_n(3);
			tex[t].view = &views[t];
			memset(&tex[t].info, 0, sizeof(tex[t].info));
			tex[t].info.sizes.x = (float)views[t].image.width;
			tex[t].info.sizes.y = (float)views[t].image.height;
		}
		rp.textures = tex;
		o.render_pass.tex_infos = tex;
		o.renderer.textures = tex;
		o.render_pass.prim = prims;
		o.render_pass.attributes = attrs;
		o.render_pass.state_vectors.resize(4);
		for (unsigned s = 0; s < 4; s++)
		{
			memset(&o.render_pass.state_vectors[s], 0, sizeof(StateVector));
			o.render_pass.state_vectors[s].combiner = rnd_n(5) ? COMBINER_TME_BIT | (rnd() & ~4u) : rnd() & ~4u;
		}

		/* every instance gets one primitive at least, so the old code reads
		 * no texture at UINT32_MAX */
		rp.num_primitives = rp.num_instances + rnd_n(MAX_PRIMS - rp.num_instances);
		const bool one_texture = rnd_n(2);
		const uint32_t shared_tex = rnd_n(rp.num_textures);
		const bool field = rnd_n(2);
		for (unsigned p = 0; p < rp.num_primitives; p++)
		{
			const uint32_t inst = p < rp.num_instances ? p : rnd_n(rp.num_instances);
			uint32_t state = rnd() & ~((7u << STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET) | 0xfffu |
			                           (1u << STATE_BIT_SPRITE) | (1u << STATE_BIT_PERSPECTIVE));
			state |= inst << STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET;
			state |= rnd_n(4);
			if (rnd_n(12))
				state |= 1u << STATE_BIT_SPRITE;
			const bool stq = rnd_n(2);
			if (stq)
				state |= 1u << STATE_BIT_PERSPECTIVE;
			memset(&prims[p], 0, sizeof(prims[p]));
			prims[p].state = state;
			uint32_t t = one_texture && rnd_n(16) ? shared_tex : rnd_n(rp.num_textures + 1);
			if (rnd_n(40) == 0)
				t = (1u << 15) | rnd_n(1u << 15); /* feedback */
			prims[p].tex = t | (rnd() & 0xffff0000u);

			for (unsigned v = 0; v < 3; v++)
			{
				VertexAttribute &a = attrs[3 * p + v];
				memset(&a, 0, sizeof(a));
				const float w = tex[t < MAX_TEX ? t : 0].info.sizes.x, h = tex[t < MAX_TEX ? t : 0].info.sizes.y;
				float x = rnd_n(2) ? (float)rnd_n((uint32_t)w + 16) : rnd_f(-32.0f, w + 32.0f);
				float y = field ? (v ? (float)(448 + 32 * rnd_n(5) + (int)rnd_n(7) - 3) : (float)rnd_n(5)) :
				                  rnd_f(-8.0f, h + 8.0f);
				a.uv.x = (uint16_t)((int)(x * 16.0f) & 0xffff);
				a.uv.y = (uint16_t)((int)(y * 16.0f) & 0xffff);
				a.q = rnd_n(4) ? 1.0f : rnd_f(0.25f, 4.0f);
				a.st.x = x / w * a.q;
				a.st.y = y / h * a.q;
				if (stq && rnd_n(30) == 0)
				{
					static const float bad[] = { 0.0f, -0.0f, INFINITY, -INFINITY, NAN };
					a.q = bad[rnd_n(5)];
				}
			}
		}

		o.promote(rp);

		for (uint32_t inst = 0; inst < rp.num_instances; inst++)
		{
			instances++;
			Copy got = {};
			const uint32_t ti = pgs_backbuffer_blit_texture(prims, rp.num_primitives,
			                                                o.render_pass.state_vectors.data(), inst, rp.num_textures);
			if (ti != UINT32_MAX && rp.textures[ti].view->get_image().get_create_info().levels <= 1)
			{
				int32_t lo[2], hi[2];
				if (pgs_backbuffer_blit_region(prims, attrs, rp.num_primitives, inst, &rp.textures[ti].info.sizes.x,
				                               lo, hi))
				{
					const Vulkan::Image &img = o.render_pass.tex_infos[ti].view->get_image();
					if (pgs_backbuffer_blit_snap(lo, hi, int32_t(img.get_width()), int32_t(img.get_height())))
					{
						got.made = true;
						got.rect.offset.x = lo[0];
						got.rect.offset.y = lo[1];
						got.rect.extent.width = uint32_t(hi[0] - lo[0]);
						got.rect.extent.height = uint32_t(hi[1] - lo[1]);
						got.texture = int(ti);
					}
				}
			}
			const Copy &ref = o.promoted[inst].img.c;
			promoted += ref.made;
			if (memcmp(&ref, &got, sizeof(ref)) && fails++ < 5)
				printf("FAIL %u/%u: %d %d %d %u %u tex %d / %d %d %d %u %u tex %d\n", it, inst, ref.made,
				       ref.rect.offset.x, ref.rect.offset.y, ref.rect.extent.width, ref.rect.extent.height, ref.texture,
				       got.made, got.rect.offset.x, got.rect.offset.y, got.rect.extent.width,
				       got.rect.extent.height, got.texture);
		}
	}
	printf("%s: pgs_backbuffer, %u passes (%u instances, %u promoted), %u differ\n", fails ? "FAIL" : "PASS", n,
	       instances, promoted, fails);
	return fails ? 1 : 0;
}
