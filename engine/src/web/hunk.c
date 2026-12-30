/*
This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program; if not, write to the Free Software Foundation, Inc.,
51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
*/

#include "shared/shared.h"
#include "system/hunk.h"

void Hunk_Init(void)
{
}

void Hunk_Begin(memhunk_t *hunk, size_t maxsize)
{
    hunk->cursize = 0;
    hunk->maxsize = Q_ALIGN(maxsize, 64);
    hunk->base = malloc(hunk->maxsize);
    if (!hunk->base)
        Com_Error(ERR_FATAL, "%s: couldn't allocate %zu bytes", __func__, hunk->maxsize);
    hunk->mapped = hunk->maxsize;
}

void *Hunk_TryAlloc(memhunk_t *hunk, size_t size, size_t align)
{
    void *buf;

    Q_assert(size <= SIZE_MAX - (align - 1));
    Q_assert(hunk->cursize <= hunk->maxsize);

    size = Q_ALIGN(size, align);
    if (size > hunk->maxsize - hunk->cursize)
        return NULL;

    buf = (byte *)hunk->base + hunk->cursize;
    hunk->cursize += size;

    // callers rely on fresh pages being zero
    return memset(buf, 0, size);
}

void *Hunk_Alloc(memhunk_t *hunk, size_t size, size_t align)
{
    void *buf = Hunk_TryAlloc(hunk, size, align);
    if (!buf)
        Com_Error(ERR_FATAL, "%s: couldn't allocate %zu bytes", __func__, size);
    return buf;
}

void Hunk_FreeToWatermark(memhunk_t *hunk, size_t size)
{
    Q_assert(size <= hunk->cursize);
    hunk->cursize = size;
}

void Hunk_End(memhunk_t *hunk)
{
    size_t newsize = Q_ALIGN(max(hunk->cursize, 1), 64);

    if (newsize < hunk->maxsize) {
        // pointers into the hunk exist already: it must shrink in place
        void *buf = realloc(hunk->base, newsize);
        if (buf != hunk->base)
            Com_Error(ERR_FATAL, "%s: block moved while shrinking", __func__);
    }

    hunk->mapped = newsize;
}

void Hunk_Free(memhunk_t *hunk)
{
    free(hunk->base);
    memset(hunk, 0, sizeof(*hunk));
}
