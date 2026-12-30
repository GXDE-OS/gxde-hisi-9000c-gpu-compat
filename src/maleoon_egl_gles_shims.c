/*
 * MIT License — maleoon910-wayland-compat
 * GLES2 shims (GL_VERSION/GL_EXTENSIONS, GLSL rewriter, reset status).
 */
#include "maleoon_glvnd_internal.h"

/* ==================== GLES2 shims (dispatched via libGLdispatch) ==================== */
MALEOON_INTERNAL const unsigned char *m_glGetString(unsigned int name) {
    const struct hisi_egl_api *api = egl_api();
    const unsigned char *s = api->glGetString ? api->glGetString(name) : NULL;
    if (!s) return NULL;

    if (name == 0x1F02 /* GL_VERSION */) {
        static pthread_mutex_t vmu = PTHREAD_MUTEX_INITIALIZER;
        static char vbuf[128] = {0};
        pthread_mutex_lock(&vmu);
        if (!vbuf[0]) {
            const char *orig = (const char *)s;
            if (strstr(orig, "0.8.0") == NULL) {
                snprintf(vbuf, sizeof(vbuf), "%s (Maleoon 0.8.0)", orig);
            } else {
                snprintf(vbuf, sizeof(vbuf), "%s", orig);
            }
        }
        pthread_mutex_unlock(&vmu);
        return (const unsigned char *)vbuf;
    }

    if (name != 0x1F03 /* GL_EXTENSIONS */) return s;

    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    static char *patched = NULL;
    pthread_mutex_lock(&mu);
    if (!patched) {
        const char *orig = (const char *)s;
        int need_unpack = (strstr(orig, "GL_EXT_unpack_subimage") == NULL);
        int need_map = (strstr(orig, "GL_EXT_map_buffer_range") == NULL);
        if (need_unpack || need_map) {
            size_t len = strlen(orig) + 64;
            patched = (char *)malloc(len);
            if (patched) {
                snprintf(patched, len, "%s%s%s", orig,
                         need_unpack ? " GL_EXT_unpack_subimage" : "",
                         need_map ? " GL_EXT_map_buffer_range" : "");
            }
        }
    }
    const unsigned char *ret = patched ? (const unsigned char *)patched : s;
    pthread_mutex_unlock(&mu);
    return ret;
}

/*
 * Sanitize GLSL ES 3.00+ shaders for Maleoon 910's strict compiler:
 *  1. Rewrite bare `GL_OES_standard_derivatives` in #if/#elif lines to
 *     `defined(GL_OES_standard_derivatives)` (Maleoon's preprocessor rejects
 *     undefined GL_* identifiers in #if with P0008, while KWin 6.7.x writes
 *     `#if GL_OES_standard_derivatives && ...` in #version 300 es shaders).
 *  2. Hoist any #extension directives that appear after non-preprocessor tokens
 *     (e.g. after `precision highp float;`, which Maleoon rejects per GLSL ES
 *     §3.3 with P0001) to immediately after `#version 3xx es`, mapping
 *     `GL_OES_EGL_image_external` -> `GL_OES_EGL_image_external_essl3` and
 *     dropping `GL_OES_standard_derivatives` (core in ESSL 3.00+).
 *  3. Inject `#define texture2D texture` when `texture2D` is used in ESSL 3.00+.
 */
static int line_is_non_preproc(const char *s, size_t len) {
    size_t i = 0;
    while (i < len && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r')) i++;
    if (i >= len) return 0;
    if (s[i] == '#') return 0;
    if (s[i] == '/' && i + 1 < len && (s[i + 1] == '/' || s[i + 1] == '*')) return 0;
    return 1;
}

MALEOON_INTERNAL void m_glShaderSource(unsigned int shader, int count, const char *const *string, const int *length) {
    const struct hisi_egl_api *api = egl_api();
    if (!api->glShaderSource) return;
    if (count <= 0 || !string) { api->glShaderSource(shader, count, string, length); return; }

    size_t total = 0;
    for (int i = 0; i < count; i++) {
        if (!string[i]) continue;
        total += (length && length[i] >= 0) ? (size_t)length[i] : strlen(string[i]);
    }
    char *joined = (char *)malloc(total + 1);
    if (!joined) { api->glShaderSource(shader, count, string, length); return; }

    size_t pos = 0;
    for (int i = 0; i < count; i++) {
        if (!string[i]) continue;
        size_t n = (length && length[i] >= 0) ? (size_t)length[i] : strlen(string[i]);
        memcpy(joined + pos, string[i], n);
        pos += n;
    }
    joined[pos] = '\0';

    char *ver = strstr(joined, "#version 300 es");
    if (!ver) ver = strstr(joined, "#version 310 es");
    if (!ver) ver = strstr(joined, "#version 320 es");

    if (!ver) {
        free(joined);
        api->glShaderSource(shader, count, string, length);
        return;
    }

    int need_tex2d = (strstr(joined, "texture2D") != NULL && strstr(joined, "#define texture2D") == NULL);
    int has_std_deriv = (strstr(joined, "GL_OES_standard_derivatives") != NULL);
    int has_ext = (strstr(joined, "#extension") != NULL);

    if (!need_tex2d && !has_std_deriv && !has_ext) {
        free(joined);
        api->glShaderSource(shader, count, string, length);
        return;
    }

    char *ver_nl = strchr(ver, '\n');
    if (!ver_nl) {
        free(joined);
        api->glShaderSource(shader, count, string, length);
        return;
    }

    /* Build hoisted extension block and rewritten body after #version line */
    char hoisted[1024];
    size_t hoisted_len = 0;
    hoisted[0] = '\0';

    size_t body_cap = pos * 2 + 256;
    char *body = (char *)malloc(body_cap);
    if (!body) {
        free(joined);
        api->glShaderSource(shader, count, string, length);
        return;
    }
    size_t body_len = 0;
    int modified = 0;
    int saw_non_preproc = 0;
    int in_block_comment = 0;

    const char *p = ver_nl + 1;
    const char *end = joined + pos;
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        size_t line_len = nl ? (size_t)(nl - p + 1) : (size_t)(end - p);

        /* Trim leading whitespace to inspect preprocessor directives */
        size_t lead = 0;
        while (lead < line_len && (p[lead] == ' ' || p[lead] == '\t')) lead++;
        const char *t = p + lead;
        size_t tlen = line_len - lead;

        if (!in_block_comment && saw_non_preproc && tlen >= 10 && strncmp(t, "#extension", 10) == 0 &&
            (tlen == 10 || t[10] == ' ' || t[10] == '\t')) {
            /* Extract extension name token */
            size_t k = 10;
            while (k < tlen && (t[k] == ' ' || t[k] == '\t')) k++;
            size_t ns = k;
            while (k < tlen && ((t[k] >= 'A' && t[k] <= 'Z') || (t[k] >= 'a' && t[k] <= 'z') ||
                                (t[k] >= '0' && t[k] <= '9') || t[k] == '_')) {
                k++;
            }
            size_t nlen = k - ns;
            if (nlen > 0 && nlen < 96) {
                char ename[96];
                memcpy(ename, t + ns, nlen);
                ename[nlen] = '\0';
                const char *emit_name = ename;
                if (strcmp(ename, "GL_OES_standard_derivatives") == 0) {
                    emit_name = NULL; /* Core in ESSL 3.00+ */
                } else if (strcmp(ename, "GL_OES_EGL_image_external") == 0) {
                    emit_name = "GL_OES_EGL_image_external_essl3";
                }
                if (emit_name && strstr(hoisted, emit_name) == NULL) {
                    int w = snprintf(hoisted + hoisted_len, sizeof(hoisted) - hoisted_len,
                                     "#extension %s : enable\n", emit_name);
                    if (w > 0 && hoisted_len + (size_t)w < sizeof(hoisted)) {
                        hoisted_len += (size_t)w;
                    }
                }
            }
            /* Neutralize late #extension in place to preserve line structure */
            if (body_len + line_len + 4 >= body_cap) {
                body_cap = (body_len + line_len + 256) * 2;
                char *nb = (char *)realloc(body, body_cap);
                if (!nb) break;
                body = nb;
            }
            memcpy(body + body_len, "// ", 3);
            body_len += 3;
            memcpy(body + body_len, p, line_len);
            body_len += line_len;
            modified = 1;
            p += line_len;
            continue;
        }

        int is_if_expr = (tlen >= 4 && strncmp(t, "#if", 3) == 0 &&
                          (t[3] == ' ' || t[3] == '\t' || t[3] == '(')) ||
                         (tlen >= 6 && strncmp(t, "#elif", 5) == 0 &&
                          (t[5] == ' ' || t[5] == '\t' || t[5] == '('));
        if (!in_block_comment && has_std_deriv && is_if_expr) {
            /* Rewrite bare GL_OES_standard_derivatives -> defined(GL_OES_standard_derivatives) */
            const char *tok = "GL_OES_standard_derivatives";
            size_t tok_len = strlen(tok);
            const char *cur = p;
            const char *lend = p + line_len;
            while (cur < lend) {
                const char *hit = NULL;
                for (const char *s = cur; s + tok_len <= lend; s++) {
                    if (memcmp(s, tok, tok_len) == 0) { hit = s; break; }
                }
                if (!hit) {
                    size_t rem = (size_t)(lend - cur);
                    if (body_len + rem + 32 >= body_cap) {
                        body_cap = (body_len + rem + 256) * 2;
                        char *nb = (char *)realloc(body, body_cap);
                        if (!nb) break;
                        body = nb;
                    }
                    memcpy(body + body_len, cur, rem);
                    body_len += rem;
                    break;
                }
                int already_defined = (hit >= p + 8 && memcmp(hit - 8, "defined(", 8) == 0) ||
                                      (hit >= p + 8 && memcmp(hit - 8, "defined ", 8) == 0);
                size_t before = (size_t)(hit - cur);
                size_t add = before + tok_len + (already_defined ? 0 : 9);
                if (body_len + add + 32 >= body_cap) {
                    body_cap = (body_len + add + 256) * 2;
                    char *nb = (char *)realloc(body, body_cap);
                    if (!nb) break;
                    body = nb;
                }
                memcpy(body + body_len, cur, before);
                body_len += before;
                if (already_defined) {
                    memcpy(body + body_len, tok, tok_len);
                    body_len += tok_len;
                } else {
                    memcpy(body + body_len, "defined(", 8);
                    body_len += 8;
                    memcpy(body + body_len, tok, tok_len);
                    body_len += tok_len;
                    body[body_len++] = ')';
                    modified = 1;
                }
                cur = hit + tok_len;
            }
            p += line_len;
            continue;
        }

        if (!in_block_comment && !saw_non_preproc && line_is_non_preproc(p, line_len)) {
            saw_non_preproc = 1;
        }

        /* Track simple multi-line block comments */
        for (size_t i = 0; i + 1 < line_len; i++) {
            if (!in_block_comment && p[i] == '/' && p[i + 1] == '/') break;
            if (!in_block_comment && p[i] == '/' && p[i + 1] == '*') { in_block_comment = 1; i++; }
            else if (in_block_comment && p[i] == '*' && p[i + 1] == '/') { in_block_comment = 0; i++; }
        }

        if (body_len + line_len + 16 >= body_cap) {
            body_cap = (body_len + line_len + 256) * 2;
            char *nb = (char *)realloc(body, body_cap);
            if (!nb) break;
            body = nb;
        }
        memcpy(body + body_len, p, line_len);
        body_len += line_len;
        p += line_len;
    }

    if (modified || need_tex2d) {
        size_t prefix_len = (size_t)((ver_nl + 1) - joined);
        const char *tex_def = need_tex2d ? "#define texture2D texture\n" : "";
        size_t tex_def_len = strlen(tex_def);
        size_t out_len = prefix_len + hoisted_len + tex_def_len + body_len;
        char *out = (char *)malloc(out_len + 1);
        if (out) {
            size_t o = 0;
            memcpy(out + o, joined, prefix_len); o += prefix_len;
            if (hoisted_len) { memcpy(out + o, hoisted, hoisted_len); o += hoisted_len; }
            if (tex_def_len) { memcpy(out + o, tex_def, tex_def_len); o += tex_def_len; }
            memcpy(out + o, body, body_len); o += body_len;
            out[o] = '\0';
            const char *ptrs[1] = { out };
            int lens[1] = { (int)out_len };
            api->glShaderSource(shader, 1, ptrs, lens);
            free(out);
            free(body);
            free(joined);
            return;
        }
    }

    free(body);
    free(joined);
    api->glShaderSource(shader, count, string, length);
}

MALEOON_INTERNAL unsigned int m_glGetGraphicsResetStatus(void) {
    const struct hisi_egl_api *api = egl_api();
    return api->glGetGraphicsResetStatus ? api->glGetGraphicsResetStatus() : 0;
}

