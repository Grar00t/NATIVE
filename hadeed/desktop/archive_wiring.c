/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see LICENSE.
 *
 * ZIP, and so DOCX and XLSX, through miniz over the decoder arena. */
#include "codecs.h"
#include <miniz.h>

static void *zip_alloc(void *opaque, size_t items, size_t size)
{
    (void)opaque;
    return size && items > CODEC_ARENA_BYTES / size ? NULL : codec_alloc(items * size);
}

static void *zip_realloc(void *opaque, void *address, size_t items, size_t size)
{
    (void)opaque;
    return size && items > CODEC_ARENA_BYTES / size ? NULL : codec_realloc(address, items * size);
}

static void zip_free(void *opaque, void *address)
{
    (void)opaque;
    codec_free(address);
}

static int zip_open(mz_zip_archive *zip, const void *bytes, size_t size)
{
    codec_arena_reset();
    mz_zip_zero_struct(zip);
    zip->m_pAlloc = zip_alloc;
    zip->m_pRealloc = zip_realloc;
    zip->m_pFree = zip_free;
    return bytes && size && mz_zip_reader_init_mem(zip, bytes, size, 0) ? 0 : -1;
}

int hadeed_zip_entry(const void *bytes, size_t size, unsigned index, struct hal_zip_entry *entry)
{
    mz_zip_archive zip;
    if (zip_open(&zip, bytes, size)) return -1;
    const mz_uint count = mz_zip_reader_get_num_files(&zip);
    int result = count > 0x7fffffffU ? -1 : (int)count;
    if (entry && index < count) {
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&zip, index, &st)) {
            result = -1;
        } else {
            size_t n = 0;
            for (; st.m_filename[n] && n + 1U < sizeof entry->name; ++n) entry->name[n] = st.m_filename[n];
            entry->name[n] = '\0';
            entry->size = st.m_uncomp_size > 0xffffffffU ? 0xffffffffU : (unsigned)st.m_uncomp_size;
            entry->folder = st.m_is_directory ? 1 : 0;
        }
    }
    (void)mz_zip_reader_end(&zip);
    return result;
}

long hadeed_zip_read(const void *bytes, size_t size, unsigned index, void *out, size_t capacity)
{
    mz_zip_archive zip;
    mz_zip_archive_file_stat st;
    long result = -1;
    if (zip_open(&zip, bytes, size)) return -1;
    if (index < mz_zip_reader_get_num_files(&zip) && mz_zip_reader_file_stat(&zip, index, &st) &&
        !st.m_is_directory && st.m_uncomp_size <= capacity &&
        mz_zip_reader_extract_to_mem(&zip, index, out, capacity, 0))
        result = (long)st.m_uncomp_size;
    (void)mz_zip_reader_end(&zip);
    return result;
}
