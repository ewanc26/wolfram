/* stb_image keeps its last failure reason in a thread-local variable. On the
 * 3DS that variable, touched from a thread made with libctru's threadCreate,
 * corrupts memory the first time a JPEG is decoded there: Indigo's avatar
 * loader crashed in the C library's printf a moment after a successful decode,
 * with text from the decoded data where a FILE pointer should be. Without
 * thread-local storage the reason is one shared pointer to a string literal;
 * nothing here reads it. */
#define STBI_NO_THREAD_LOCALS
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"
#include "wolfram/image.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>

wf_status wf_image_dimensions(const void *data, size_t len, int *out_w,
                              int *out_h) {
    if (!data || len == 0 || !out_w || !out_h) return WF_ERR_INVALID_ARG;
    int w = 0, h = 0, comp = 0;
    if (!stbi_info_from_memory((const unsigned char *)data, (int)len, &w, &h,
                               &comp))
        return WF_ERR_PARSE;
    *out_w = w;
    *out_h = h;
    return WF_OK;
}

/* Box-filter downscale from sw*sh to dw*dh RGBA.
 *
 * Averaging is done premultiplied: a fully transparent pixel must contribute
 * its alpha and nothing else, or a black background behind a logo would bleed
 * into the logo's edges and give them a dark fringe. That is invisible against
 * an opaque image and very visible against a transparent one. */
static unsigned char *box_downscale_rgba(const unsigned char *src, int sw,
                                         int sh, int dw, int dh) {
    unsigned char *out = (unsigned char *)malloc((size_t)dw * (size_t)dh * 4u);
    if (!out) return NULL;
    for (int dy = 0; dy < dh; dy++) {
        const int sy0 = (int)((long)dy * sh / dh);
        int sy1 = (int)((long)(dy + 1) * sh / dh);
        if (sy1 <= sy0) sy1 = sy0 + 1;
        unsigned char *dst = out + (size_t)dy * (size_t)dw * 4u;
        for (int dx = 0; dx < dw; dx++) {
            const int sx0 = (int)((long)dx * sw / dw);
            int sx1 = (int)((long)(dx + 1) * sw / dw);
            if (sx1 <= sx0) sx1 = sx0 + 1;
            unsigned int sa = 0, sr = 0, sg = 0, sb = 0;
            for (int sy = sy0; sy < sy1 && sy < sh; sy++) {
                const unsigned char *row = src + (size_t)sy * (size_t)sw * 4u;
                for (int sx = sx0; sx < sx1 && sx < sw; sx++) {
                    const unsigned char *p = row + (size_t)sx * 4u;
                    sa += p[3];
                    sr += (unsigned int)p[0] * p[3];
                    sg += (unsigned int)p[1] * p[3];
                    sb += (unsigned int)p[2] * p[3];
                }
            }
            dst[dx * 4 + 0] = sa ? (unsigned char)(sr / sa) : 0;
            dst[dx * 4 + 1] = sa ? (unsigned char)(sg / sa) : 0;
            dst[dx * 4 + 2] = sa ? (unsigned char)(sb / sa) : 0;
            dst[dx * 4 + 3] =
                (unsigned char)(sa / (unsigned int)((sy1 - sy0) * (sx1 - sx0)));
        }
    }
    return out;
}

/* Fit sw*sh inside max_dim without changing the aspect ratio, and never round
 * a dimension down to zero. Callers only use this when the source is larger
 * than max_dim on at least one side. */
static void fit_dims(int sw, int sh, int max_dim, int *dw, int *dh) {
    if (sw >= sh) {
        *dw = max_dim;
        *dh = (int)((long)sh * max_dim / sw);
        if (*dh < 1) *dh = 1;
    } else {
        *dh = max_dim;
        *dw = (int)((long)sw * max_dim / sh);
        if (*dw < 1) *dw = 1;
    }
}

/* Row bounds of destination index i when sn source rows (or columns) map to
 * dn destination rows (or columns). Same boxes as box_downscale_rgba. */
static int box_lo(int i, int sn, int dn) {
    return (int)((long)i * sn / dn);
}
static int box_hi(int i, int sn, int dn) {
    int hi = (int)((long)(i + 1) * sn / dn);
    return hi <= box_lo(i, sn, dn) ? box_lo(i, sn, dn) + 1 : hi;
}

/* Streaming JPEG downscale. stb_image can only hand back the whole
 * full-size RGBA image, so for a JPEG this runs stb's own resample and
 * colour-conversion steps one source row at a time, into a single row buffer,
 * and folds each row into the destination box sums as it goes. The full RGBA
 * source is never allocated; the transient is the component planes stb
 * already keeps, plus one source row and the destination accumulators.
 *
 * The box sums are the same integers box_downscale_rgba would sum, so the
 * output is bit-identical to decode-then-downscale.
 *
 * Only 1- and 3-component JPEGs take this path. Anything else (CMYK, YCCK)
 * returns WF_ERR_UNSUPPORTED and the caller falls back to the full decode. */
static wf_status jpeg_downscale_rgba(const unsigned char *data, int len, int sw,
                                     int sh, int dw, int dh,
                                     unsigned char **out_pixels) {
    *out_pixels = NULL;
    stbi__context s;
    stbi__jpeg *z = (stbi__jpeg *)stbi__malloc(sizeof(stbi__jpeg));
    unsigned char *row = (unsigned char *)malloc((size_t)sw * 4u);
    unsigned int *acc =
        (unsigned int *)calloc((size_t)dw * 4u, sizeof(unsigned int));
    unsigned char *dst = (unsigned char *)malloc((size_t)dw * (size_t)dh * 4u);
    if (!z || !row || !acc || !dst) {
        free(z);
        free(row);
        free(acc);
        free(dst);
        return WF_ERR_ALLOC;
    }
    memset(z, 0, sizeof(*z));
    stbi__start_mem(&s, (const stbi_uc *)data, len);
    z->s = &s;
    stbi__setup_jpeg(z);

    wf_status status = WF_OK;
    if (!stbi__decode_jpeg_image(z) || z->s->img_x != sw || z->s->img_y != sh ||
        (z->s->img_n != 1 && z->s->img_n != 3)) {
        status = WF_ERR_PARSE;
        goto done;
    }

    {
        const int img_n = z->s->img_n;
        const int is_rgb =
            img_n == 3 &&
            (z->rgb == 3 || (z->app14_color_transform == 0 && !z->jfif));
        const int decode_n = (img_n == 3 && !is_rgb) ? 3 : img_n;
        stbi__resample res_comp[4];
        stbi_uc *coutput[4] = {NULL, NULL, NULL, NULL};
        int k, dx, dy = 0, dy_lo = 0, dy_hi = box_hi(0, sh, dh);
        int sy;

        for (k = 0; k < decode_n; ++k) {
            stbi__resample *r = &res_comp[k];
            z->img_comp[k].linebuf = (stbi_uc *)stbi__malloc((size_t)sw + 3u);
            if (!z->img_comp[k].linebuf) {
                status = WF_ERR_ALLOC;
                goto done;
            }
            r->hs = z->img_h_max / z->img_comp[k].h;
            r->vs = z->img_v_max / z->img_comp[k].v;
            r->ystep = r->vs >> 1;
            r->w_lores = (sw + r->hs - 1) / r->hs;
            r->ypos = 0;
            r->line0 = r->line1 = z->img_comp[k].data;
            if (r->hs == 1 && r->vs == 1)
                r->resample = resample_row_1;
            else if (r->hs == 1 && r->vs == 2)
                r->resample = stbi__resample_row_v_2;
            else if (r->hs == 2 && r->vs == 1)
                r->resample = stbi__resample_row_h_2;
            else if (r->hs == 2 && r->vs == 2)
                r->resample = z->resample_row_hv_2_kernel;
            else
                r->resample = stbi__resample_row_generic;
        }

        for (sy = 0; sy < sh; ++sy) {
            /* Resample and colour-convert source row sy into RGBA, exactly as
             * load_jpeg_image does for n == 4. */
            for (k = 0; k < decode_n; ++k) {
                stbi__resample *r = &res_comp[k];
                int y_bot = r->ystep >= (r->vs >> 1);
                coutput[k] = r->resample(
                    z->img_comp[k].linebuf, y_bot ? r->line1 : r->line0,
                    y_bot ? r->line0 : r->line1, r->w_lores, r->hs);
                if (++r->ystep >= r->vs) {
                    r->ystep = 0;
                    r->line0 = r->line1;
                    if (++r->ypos < z->img_comp[k].y)
                        r->line1 += z->img_comp[k].w2;
                }
            }
            {
                int i;
                stbi_uc *y = coutput[0];
                if (img_n == 3) {
                    if (is_rgb) {
                        for (i = 0; i < sw; ++i) {
                            row[i * 4 + 0] = y[i];
                            row[i * 4 + 1] = coutput[1][i];
                            row[i * 4 + 2] = coutput[2][i];
                            row[i * 4 + 3] = 255;
                        }
                    } else {
                        z->YCbCr_to_RGB_kernel(row, y, coutput[1], coutput[2],
                                               sw, 4);
                    }
                } else {
                    for (i = 0; i < sw; ++i) {
                        row[i * 4 + 0] = row[i * 4 + 1] = row[i * 4 + 2] = y[i];
                        row[i * 4 + 3] = 255;
                    }
                }
            }

            /* Fold the row into the current destination row's box sums. */
            for (dx = 0; dx < dw; dx++) {
                const int sx0 = box_lo(dx, sw, dw);
                const int sx1 = box_hi(dx, sw, dw);
                unsigned int *a = acc + (size_t)dx * 4u;
                for (int sx = sx0; sx < sx1; sx++) {
                    const unsigned char *p = row + (size_t)sx * 4u;
                    a[0] += (unsigned int)p[0] * p[3];
                    a[1] += (unsigned int)p[1] * p[3];
                    a[2] += (unsigned int)p[2] * p[3];
                    a[3] += p[3];
                }
            }

            /* The row ends the current destination row's box when sy+1 reaches
             * its upper bound. Emit it, then reset its sums. */
            while (dy < dh && sy + 1 >= dy_hi) {
                unsigned char *out_row = dst + (size_t)dy * (size_t)dw * 4u;
                for (dx = 0; dx < dw; dx++) {
                    const unsigned int *a = acc + (size_t)dx * 4u;
                    const unsigned int sa = a[3];
                    const unsigned int count =
                        (unsigned int)((dy_hi - dy_lo) * (box_hi(dx, sw, dw) -
                                                          box_lo(dx, sw, dw)));
                    out_row[dx * 4 + 0] = sa ? (unsigned char)(a[0] / sa) : 0;
                    out_row[dx * 4 + 1] = sa ? (unsigned char)(a[1] / sa) : 0;
                    out_row[dx * 4 + 2] = sa ? (unsigned char)(a[2] / sa) : 0;
                    out_row[dx * 4 + 3] = (unsigned char)(sa / count);
                }
                memset(acc, 0, (size_t)dw * 4u * sizeof(unsigned int));
                dy++;
                dy_lo = dy_hi;
                if (dy < dh) dy_hi = box_hi(dy, sh, dh);
            }
        }
    }

    *out_pixels = dst;
    dst = NULL;

done:
    if (z) stbi__cleanup_jpeg(z);
    free(z);
    free(row);
    free(acc);
    free(dst);
    return status;
}

wf_status wf_image_decode_rgba(const void *data, size_t len, int max_dim,
                               wf_image_rgba *out) {
    if (!out) return WF_ERR_INVALID_ARG;
    out->pixels = NULL;
    out->width = 0;
    out->height = 0;
    if (!data || len == 0) return WF_ERR_INVALID_ARG;
    /* stb takes the buffer length as an int, and a length that does not fit
     * one is not something this can decode anyway. */
    if (len > (size_t)INT_MAX) return WF_ERR_PARSE;

    /* Probe the header before decoding anything: the decode allocates the
     * full-size image, so an image past the source cap has to be refused
     * while it is still only a header. */
    int sw = 0, sh = 0, comp = 0;
    if (!stbi_info_from_memory((const unsigned char *)data, (int)len, &sw, &sh,
                               &comp))
        return WF_ERR_PARSE;
    if (sw <= 0 || sh <= 0) return WF_ERR_PARSE;
    if (sw > WF_IMAGE_MAX_SOURCE_DIM || sh > WF_IMAGE_MAX_SOURCE_DIM)
        return WF_ERR_UNSUPPORTED;

    if (max_dim > 0 && (sw > max_dim || sh > max_dim)) {
        int dw = 0, dh = 0;
        fit_dims(sw, sh, max_dim, &dw, &dh);

        /* A JPEG is downscaled row by row so the full-size RGBA image is
         * never allocated. Other formats still decode whole, then shrink. */
        const unsigned char *bytes = (const unsigned char *)data;
        if ((comp == 1 || comp == 3) && len >= 2 && bytes[0] == 0xFF &&
            bytes[1] == 0xD8) {
            unsigned char *scaled = NULL;
            wf_status st =
                jpeg_downscale_rgba(bytes, (int)len, sw, sh, dw, dh, &scaled);
            if (st != WF_OK) return st;
            out->pixels = scaled;
            out->width = dw;
            out->height = dh;
            return WF_OK;
        }
    }

    int w = 0, h = 0;
    unsigned char *pixels = stbi_load_from_memory((const unsigned char *)data,
                                                  (int)len, &w, &h, &comp, 4);
    if (!pixels) return WF_ERR_PARSE;

    int dw = w, dh = h;
    if (max_dim > 0 && (w > max_dim || h > max_dim)) {
        fit_dims(w, h, max_dim, &dw, &dh);
        if (dw == w && dh == h) {
            out->pixels = pixels;
            out->width = w;
            out->height = h;
            return WF_OK;
        }
        unsigned char *scaled = box_downscale_rgba(pixels, w, h, dw, dh);
        stbi_image_free(pixels);
        if (!scaled) return WF_ERR_ALLOC;
        out->pixels = scaled;
        out->width = dw;
        out->height = dh;
        return WF_OK;
    }

    out->pixels = pixels;
    out->width = w;
    out->height = h;
    return WF_OK;
}

void wf_image_rgba_free(wf_image_rgba *img) {
    if (!img) return;
    stbi_image_free(img->pixels);
    img->pixels = NULL;
    img->width = 0;
    img->height = 0;
}
