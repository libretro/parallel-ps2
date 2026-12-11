/* Verified retail sceVu0ViewScreenMatrix sites. The three original NOPs
 * are instruction scheduling slots, not mutable projection data. Keep the
 * intervening DIV.S instructions and vertical scale unchanged (Hor+).
 * f0 and at are caller-clobbered here, as in the original database patch.
 * FDE80 is owned by this patch, after the display replay guard and before
 * the native optimization code at FE000. */
typedef struct ttt_widescreen_profile
{
 const char* serial;
 uint32_t crc;
 uint32_t site;
} ttt_widescreen_profile;

static const ttt_widescreen_profile ttt_widescreen_profiles[] = {
 {"SLUS-20001", 0x67454C1Eu, 0x0034B014u}, /* USA 2.00 */
 {"SLUS-20001", 0xE84C9242u, 0x0034AFBCu}, /* USA 1.00 */
 {"SCES-50001", 0x0DD8941Cu, 0x0034B014u}, /* Europe 1.00 */
 {"SCES-50001", 0xD07E8F35u, 0x0034B014u}, /* Europe 2.00 */
 {"SLPS-20015", 0x40DA9BB8u, 0x0040AF4Cu}, /* Japan 1.20 */
 {"SLPS-20015", 0x844B58EEu, 0x0040AF4Cu}, /* Japan 2.00 */
 {"SLPS-20015", 0x06979F19u, 0x0034B004u}, /* Japan 3.00 */
 {"SCPS-56002", 0xD73A8856u, 0x0034B56Cu}  /* Korea */
};

#define TTT_WIDE_FACTOR 0x000FDE80u
static int s_ttt_wide_profile = -1;
static unsigned s_ttt_wide_aspect;
static uint32_t s_ttt_wide_projection;
static void ttt_wide_cache_projection(void)
{
 static const uint32_t stock[] = {0, 0x3F400000u, 0x3F555555u, 0x3F124925u, 0x3EC00000u};
 static const uint32_t cable[] = {0x3F900000u, 0x3F580000u, 0x3F700000u, 0x3F249249u, 0x3ED80000u};
 s_ttt_wide_projection = s_display_cable && s_output_active == LRPS2_DISPLAY_OUTPUT_CABLE ?
  cable[s_ttt_wide_aspect] : stock[s_ttt_wide_aspect];
}

int lrps2_patch_manager_ttt_widescreen_find(const char* serial, uint32_t crc)
{
 size_t i;
 if (!serial) return -1;
 for (i = 0; i < COUNT(ttt_widescreen_profiles); i++)
  if (crc == ttt_widescreen_profiles[i].crc &&
      !strcmp(serial, ttt_widescreen_profiles[i].serial)) return (int)i;
 return -1;
}

int lrps2_patch_manager_ttt_widescreen_title(const char* serial)
{
 size_t i;
 if (!serial) return 0;
 for (i = 0; i < COUNT(ttt_widescreen_profiles); i++)
  if (!strcmp(serial, ttt_widescreen_profiles[i].serial)) return 1;
 return 0;
}

unsigned lrps2_patch_manager_ttt_widescreen_aspect(const char* serial,
 uint32_t crc, const char* value, unsigned hint)
{
 if (lrps2_patch_manager_ttt_widescreen_find(serial, crc) < 0) return 0;
 if (!value || !strcmp(value, "auto")) return hint <= 4u ? hint : 0u;
 if (!strcmp(value, "16:9")) return 1;
 if (!strcmp(value, "16:10")) return 2;
 if (!strcmp(value, "21:9")) return 3;
 if (!strcmp(value, "32:9")) return 4;
 return 0;
}

void lrps2_patch_manager_ttt_widescreen_configure(const char* serial,
 uint32_t crc, unsigned aspect)
{
 s_ttt_wide_profile = lrps2_patch_manager_ttt_widescreen_find(serial, crc);
 s_ttt_wide_aspect = aspect <= 4u ? aspect : 0u;
 ttt_wide_cache_projection();
}

static uint32_t ttt_wide_read(const unsigned char* ram, uint32_t address)
{
 uint32_t value;
 memcpy(&value, ram + address, 4);
 return value;
}

int lrps2_patch_manager_ttt_widescreen_apply(uint32_t crc,
 const unsigned char* ram, size_t size,
 void (*write_word)(uint32_t address, uint32_t value))
{
 /* IEEE-754 round-to-nearest of (4/3)/aspect, computed independently
  * of the host compiler's float evaluation width. */
 static const int offsets[] = {-12, -8, -4, 8, 16, 20};
 static const uint32_t fingerprint[] = {
  0x46006E06u, 0x460075C6u, 0x46007E86u,
  0x4613AD43u, 0, 0x4613A503u
 };
 static const unsigned slots[] = {0, 4, 12};
 /* The old serial-only USA entry patched these real instructions in
  * v1.00. Recover only its exact, fully fingerprinted corruption. */
 static const uint32_t usa1_tail[] = {
  0x0200202Du, 0xE7B80000u, 0xE7B70014u, 0x03A0282Du,
  0xE7B50028u, 0x0080302Du, 0xE7BA0030u, 0xE7B90034u,
  0x0C0D29E0u, 0xE7B40038u
 };
 static const uint32_t replacement[] = {
  0x3C010010u, 0xC420DE80u, 0x4600C602u
 };
 const ttt_widescreen_profile* p;
 uint32_t a, b, c, want;
 size_t i;
 int original, legacy, current, repair = 0;
 if (s_ttt_wide_profile < 0) return 1;
 p = &ttt_widescreen_profiles[s_ttt_wide_profile];
 if (crc != p->crc) return 1;
 if (!ram || !write_word || size < TTT_WIDE_FACTOR + 4u ||
     size < p->site + 24u) return 0;
 for (i = 0; i < COUNT(offsets); i++)
  if (ttt_wide_read(ram, p->site + offsets[i]) != fingerprint[i]) return 0;
 a = ttt_wide_read(ram, p->site);
 b = ttt_wide_read(ram, p->site + 4u);
 c = ttt_wide_read(ram, p->site + 12u);
 original = !a && !b && !c;
 legacy = (a == 0x3C013F40u ||
           (p->crc == 0x06979F19u && a == 0x3C013F4Eu)) &&
          b == 0x44810000u && c == 0x4600C602u;
 current = a == replacement[0] && b == replacement[1] && c == replacement[2];
 /* Validate the complete instruction group before changing anything.
  * Unknown third-party hooks and partially patched states stay untouched. */
 if (!original && !legacy && !current) return 0;
 if (p->crc == 0xE84C9242u)
 {
  if (size < 0x0034B030u) return 0;
  a = ttt_wide_read(ram, 0x0034B014u);
  b = ttt_wide_read(ram, 0x0034B018u);
  c = ttt_wide_read(ram, 0x0034B020u);
  repair = a == 0x3C013F40u && b == 0x44810000u && c == 0x4600C602u;
  if (!repair && (a != usa1_tail[3] || b != usa1_tail[4] || c != usa1_tail[6])) return 0;
  for (i = 0; i < COUNT(usa1_tail); i++)
   if (i != 3u && i != 4u && i != 6u &&
       ttt_wide_read(ram, 0x0034B008u + (uint32_t)i * 4u) != usa1_tail[i]) return 0;
 }
 /* Both groups are now verified; no partial repair on a mismatch. */
 if (repair)
 {
  write_word(0x0034B014u, usa1_tail[3]);
  write_word(0x0034B018u, usa1_tail[4]);
  write_word(0x0034B020u, usa1_tail[6]);
 }
 if (s_ttt_wide_projection)
 {
  want = s_ttt_wide_projection;
  if (ttt_wide_read(ram, TTT_WIDE_FACTOR) != want)
   write_word(TTT_WIDE_FACTOR, want);
 }
 for (i = 0; i < COUNT(slots); i++)
 {
  want = s_ttt_wide_projection ? replacement[i] : 0;
  if (ttt_wide_read(ram, p->site + slots[i]) != want)
   write_word(p->site + slots[i], want);
 }
 return 1;
}
