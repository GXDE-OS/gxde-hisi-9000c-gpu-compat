/*
 * MIT License — maleoon910-wayland-compat
 *
 * Minimal zero-dependency ELF64 DT_NEEDED in-place patcher for Huawei
 * Maleoon 910 proprietary blobs (libGFX_hisi.so.0.8.0 and libhvgr.so).
 *
 * Replaces exact-length DT_NEEDED library names in .dynstr without resizing
 * any ELF section or shifting any file offset:
 *   libwayland-client.so.0 (22B) -> libmaleoon_wl_cli.so.0 (22B)
 *   libdrm.so.2            (11B) -> libm_drm.so            (11B)
 *
 * Idempotent: already-patched binaries succeed with exit code 0.
 */
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

struct needed_repl {
    const char *old_name;
    const char *new_name;
};

static const struct needed_repl g_repls[] = {
    { "libwayland-client.so.0", "libmaleoon_wl_cli.so.0" },
    { "libdrm.so.2",            "libm_drm.so"            },
};

static int patch_file(const char *path) {
    int fd = open(path, O_RDWR);
    if (fd < 0) {
        fprintf(stderr, "maleoon910-elf-patch: open(%s): %s\n", path, strerror(errno));
        return 1;
    }

    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < (off_t)sizeof(Elf64_Ehdr)) {
        fprintf(stderr, "maleoon910-elf-patch: invalid file %s\n", path);
        close(fd);
        return 1;
    }

    size_t fsz = (size_t)st.st_size;
    unsigned char *buf = (unsigned char *)malloc(fsz);
    if (!buf) {
        fprintf(stderr, "maleoon910-elf-patch: out of memory\n");
        close(fd);
        return 1;
    }

    size_t got = 0;
    while (got < fsz) {
        ssize_t n = read(fd, buf + got, fsz - got);
        if (n <= 0) {
            fprintf(stderr, "maleoon910-elf-patch: read(%s) failed\n", path);
            free(buf);
            close(fd);
            return 1;
        }
        got += (size_t)n;
    }

    Elf64_Ehdr eh;
    memcpy(&eh, buf, sizeof(eh));
    if (memcmp(eh.e_ident, ELFMAG, SELFMAG) != 0 ||
        eh.e_ident[EI_CLASS] != ELFCLASS64 ||
        eh.e_ident[EI_DATA] != ELFDATA2LSB) {
        fprintf(stderr, "maleoon910-elf-patch: %s is not ELF64 little-endian\n", path);
        free(buf);
        close(fd);
        return 1;
    }

    if (eh.e_shoff == 0 || eh.e_shnum == 0 || eh.e_shentsize < sizeof(Elf64_Shdr) ||
        eh.e_shoff + (uint64_t)eh.e_shnum * eh.e_shentsize > fsz) {
        fprintf(stderr, "maleoon910-elf-patch: %s has invalid section table\n", path);
        free(buf);
        close(fd);
        return 1;
    }

    const Elf64_Shdr *dyn_sh = NULL;
    for (uint16_t i = 0; i < eh.e_shnum; i++) {
        const Elf64_Shdr *sh = (const Elf64_Shdr *)(buf + eh.e_shoff + (size_t)i * eh.e_shentsize);
        if (sh->sh_type == SHT_DYNAMIC) {
            dyn_sh = sh;
            break;
        }
    }
    if (!dyn_sh || dyn_sh->sh_link >= eh.e_shnum) {
        fprintf(stderr, "maleoon910-elf-patch: %s has no SHT_DYNAMIC section\n", path);
        free(buf);
        close(fd);
        return 1;
    }

    const Elf64_Shdr *str_sh =
        (const Elf64_Shdr *)(buf + eh.e_shoff + (size_t)dyn_sh->sh_link * eh.e_shentsize);
    if (dyn_sh->sh_offset + dyn_sh->sh_size > fsz ||
        str_sh->sh_offset + str_sh->sh_size > fsz) {
        fprintf(stderr, "maleoon910-elf-patch: %s dynamic/dynstr out of bounds\n", path);
        free(buf);
        close(fd);
        return 1;
    }

    int patched = 0;
    int already = 0;
    size_t n_dyn = dyn_sh->sh_size / sizeof(Elf64_Dyn);
    for (size_t i = 0; i < n_dyn; i++) {
        Elf64_Dyn d;
        memcpy(&d, buf + dyn_sh->sh_offset + i * sizeof(Elf64_Dyn), sizeof(d));
        if (d.d_tag == DT_NULL) break;
        if (d.d_tag != DT_NEEDED) continue;
        if (d.d_un.d_val >= str_sh->sh_size) continue;

        size_t s_off = (size_t)str_sh->sh_offset + (size_t)d.d_un.d_val;
        size_t max_len = (size_t)(str_sh->sh_offset + str_sh->sh_size) - s_off;
        char *str = (char *)(buf + s_off);
        size_t slen = strnlen(str, max_len);
        if (slen == max_len) continue;

        for (size_t r = 0; r < sizeof(g_repls) / sizeof(g_repls[0]); r++) {
            size_t olen = strlen(g_repls[r].old_name);
            size_t nlen = strlen(g_repls[r].new_name);
            if (olen != nlen) {
                fprintf(stderr, "maleoon910-elf-patch: internal length mismatch\n");
                free(buf);
                close(fd);
                return 1;
            }
            if (slen == olen && memcmp(str, g_repls[r].old_name, olen) == 0) {
                memcpy(str, g_repls[r].new_name, nlen);
                patched++;
                break;
            }
            if (slen == nlen && memcmp(str, g_repls[r].new_name, nlen) == 0) {
                already++;
                break;
            }
        }
    }

    if (patched > 0) {
        if (lseek(fd, 0, SEEK_SET) != 0) {
            fprintf(stderr, "maleoon910-elf-patch: lseek(%s): %s\n", path, strerror(errno));
            free(buf);
            close(fd);
            return 1;
        }
        size_t put = 0;
        while (put < fsz) {
            ssize_t n = write(fd, buf + put, fsz - put);
            if (n <= 0) {
                fprintf(stderr, "maleoon910-elf-patch: write(%s): %s\n", path, strerror(errno));
                free(buf);
                close(fd);
                return 1;
            }
            put += (size_t)n;
        }
    }

    free(buf);
    close(fd);
    if (patched == 0 && already == 0) {
        fprintf(stderr, "maleoon910-elf-patch: warning: no matching DT_NEEDED found in %s\n", path);
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <elf.so> [elf2.so ...]\n", argv[0]);
        return 2;
    }
    int rc = 0;
    for (int i = 1; i < argc; i++) {
        if (patch_file(argv[i]) != 0) rc = 1;
    }
    return rc;
}
