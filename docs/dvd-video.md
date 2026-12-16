# DVD-Video

DVD movies boot through the emulated PS2 BIOS and Sony DVD Player. Video,
audio and menus execute through the guest console, including its IPU; the
core does not replace the Sony player with a host movie player. DVD-Video
uses the BIOS boot path even when Fast Boot is enabled.

## Firmware

Select your own compatible PS2 BIOS under RetroArch's system directory,
normally `pcsx2/bios`. For example, with system directory
`C:\retroarch\system`, this is `C:\retroarch\system\pcsx2\bios`.
The BIOS and available DVD Player firmware must suit the console model and
region being emulated. Firmware and keys are not supplied by this project.

The BIOS loader identifies ROMVER metadata rather than requiring a fixed
BIOS filename. Companion ROM searches beside `console.bin` try
`console.bin.rom1`, `console.rom1`, `console.bin.ROM1`, then `console.ROM1`,
with the same order for `rom2`. Missing companions do not prevent ordinary
BIOS loading, but successful BIOS loading alone does not establish that a
working DVD Player is available. There is no separate host DVD Player file
loader or dedicated DVD Player filename setting.

Keyed MagicGate authentication loads these exact files beside the selected
BIOS file, not from a separate key search directory:

| Filename | Exact size |
| --- | ---: |
| `mg_keystore.bin` | 1024 bytes |
| `mg_card_keystore.bin` | 96 bytes |
| `mg_keystore_key.bin` | 16 bytes |

All three are needed when using this legacy container format. They must contain suitable
console key material; filenames and correct sizes alone do not establish
compatibility. Missing or incorrectly sized files leave the existing fixed
MagicGate replies in use. Retail BIOSes select the retail key set; COH-H
arcade BIOSes select the arcade set. Arcade application-type `0x07` KELFs
additionally use `mg_kelf07_kbit.bin` and `mg_kelf07_kc.bin`, each exactly
16 bytes; these two files are not retail DVD Player prerequisites.

Users who already have decoded retail key material can build the standalone
[keystore converter](../tools/mg-key-convert/README.md) to create the three
loader files locally. The converter includes no console keys or firmware.
Its explicit partial DVD-only mode must use a separate DVD configuration;
it does not produce a complete hardware dump or universal console key set.

## Direct decoded profiles

The core can read the converter's named hexadecimal input directly, without
generating or writing any binary keystore files. Put one of these files
beside the selected BIOS:

| Filename | Selected for | Required fields |
| --- | --- | --- |
| `mg_retail_keys.txt` | Retail BIOS | All fields |
| `mg_arcade_keys.txt` | Arcade BIOS | All fields; arcade values |
| `mg_dvd_keys.txt` | Retail BIOS with DVD-Video content | All except the four `icvps2...` fields |

Use the [converter's input format](../tools/mg-key-convert/README.md#supply-the-input)
and blank template. The core and converter share the same bounded streaming
parser. Blank optional entries must be removed, not left empty. This checks
format and completeness; it cannot establish that the values are authentic
or compatible. No secrets or firmware are built in or downloaded.

Existing binary keystores take priority. If **any** of the three legacy
files exists, the complete valid set is required; incomplete or malformed
legacy input is never silently replaced by a decoded profile. A matching
complete decoded profile takes priority over the DVD-only profile, and an
invalid complete profile blocks that fallback. Errors name files/fields in
the RetroArch log without printing key values. Arcade profiles retain the
separate application-type `0x07` requirements described above.

The DVD-only profile is ignored for games and arcade BIOSes. It permits
unbound mode-0 player KELFs only; card-bound modes and console-binding flags
are explicitly refused, including incompatible loaded MagicGate states.
Its capability restriction remains in effect even if all optional fields
are supplied. Use a complete profile for broader emulation. Existing legacy
containers have no partial-profile marker and retain their prior behavior;
keep converter-generated partial containers in a separate DVD configuration.

Keep text profiles private: they contain decoded key material. Import occurs
at console reset before guest execution and does not create converted files
or perform host file I/O during individual MagicGate commands.

Regression checks load 88 catalog BIOS images and four existing BIOS
images on Linux and Windows with unchanged version/region metadata. This
checks BIOS compatibility, not successful DVD Player authentication.

## Physical discs

Physical CD/DVD content ignores Fast CD/DVD Access and the supported
game-specific Fast I/O options. It uses normal drive timing and I/O paths.

Before a physical DVD-Video disc reaches guest execution, native
libretro-common code prepares a verified CSS key map for its VMGM menu,
VTS menus and concatenated VTS title VOB domains. Candidate-key checks
decode bounded private samples during preparation only. They do not feed
host-decoded frames to the emulated console.

The published map transforms owned sector-cache buffers before the guest
receives them. Runtime transformation performs no allocation, drive key
requests or key recovery. Preparation fails if the required keys cannot
be established; encrypted sectors are not silently delivered as clear
movie data. Ordinary game-disc readers keep their original operations.
Loading content does not write or change the drive's persistent region
settings.

Physical-disc preparation, sector transformation and Sony DVD Player
playback have been tested on Windows with an SCPH-70004 BIOS and DVD Player
3.10 ROM. With external retail MagicGate material configured, the inserted
commercial DVD reached its interactive menu and main feature. Chapter
advance and Sony pause/resume worked; per-process Windows audio metering
confirmed nonzero movie output, silence during pause, then output on resume.

This validates that configuration, not every BIOS or DVD. Matching player
firmware and appropriate MagicGate material remain necessary. Keep partial
or DVD-only key configurations separate from ordinary game and arcade setups.
