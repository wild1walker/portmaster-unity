// stb_vorbis (runtime/thirdparty/stb/stb_vorbis.c, v1.22, public domain or MIT: THIRD_PARTY.md) for
// wwplay.c: Ogg Vorbis decoded from memory (the mapped .uaww.pak)
#define STB_VORBIS_NO_STDIO
#include "../thirdparty/stb/stb_vorbis.c"

// n samples on without their sound: stb_vorbis_seek_frame's walk from here (the packets before are passed over
// undecoded, the one before the sample decoded for its window), without its search through the file's pages
int wwplay_vorbis_forward(stb_vorbis *f, unsigned n)
{
    unsigned have = (unsigned)(f->channel_buffer_end - f->channel_buffer_start);
    if (n <= have) { f->channel_buffer_start += n; return 1; }
    if (!f->current_loc_valid) return 0;
    uint32 to = f->current_loc + (n - have), most = (f->blocksize_1 * 3 - f->blocksize_0) >> 2;
    f->channel_buffer_start = f->channel_buffer_end;
    while (f->current_loc < to) {
        int ls, le, rs, re, mode;
        if (!peek_decode_initial(f, &ls, &le, &rs, &re, &mode)) return 0;
        if (f->current_loc + (rs - ls) > to) break;
        if (f->current_loc + (rs - ls) + most > to) { if (!vorbis_pump_first_frame(f)) return 0; }
        else {
            f->current_loc += rs - ls;
            f->previous_length = 0;
            maybe_start_packet(f);
            flush_packet(f);
        }
    }
    if (f->current_loc == to) return 1;
    unsigned at = f->current_loc;
    if (!stb_vorbis_get_frame_float(f, NULL, NULL)) return 0;
    f->channel_buffer_start += to - at;
    return f->channel_buffer_start <= f->channel_buffer_end;
}
