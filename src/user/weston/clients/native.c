#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <cairo-ft.h>
#include <ft2build.h>
#include FT_FREETYPE_H

int os_resize_anonymous_file(int fd, off_t size)
{
	return ftruncate(fd, size);
}

int os_create_anonymous_file(off_t size)
{
	int fd = shm_open(SHM_ANON, O_RDWR, 0600);
	if (fd >= 0 && ftruncate(fd, size)) {
		int error = errno;
		close(fd);
		errno = error;
		return -1;
	}
	return fd;
}

/* OpenSillicon PTYs are anonymous pairs without TIOCSCTTY. */
int login_tty(int slave)
{
	for (int i = 0; i < 3; i++)
		if (dup2(slave, i) < 0)
			return -1;
	if (slave > 2)
		close(slave);
	return 0;
}

/* The image has no fontconfig database. Bind the two shipped families
 * directly and retain the underlying FT_Face for the Cairo face lifetime. */
void __wrap_cairo_select_font_face(cairo_t *cr, const char *family,
	cairo_font_slant_t slant, cairo_font_weight_t weight)
{
	static FT_Library library;
	static cairo_font_face_t *faces[2][2];
	int mono = !strcmp(family, "monospace");
	int bold = weight == CAIRO_FONT_WEIGHT_BOLD;
	if (!faces[mono][bold]) {
		char path[128];
		FT_Face face;
		snprintf(path, sizeof path, "/usr/share/weston/Liberation%s-%s.ttf",
			mono ? "Mono" : "Sans", bold ? "Bold" : "Regular");
		if ((!library && FT_Init_FreeType(&library)) ||
		    FT_New_Face(library, path, 0, &face)) {
			fprintf(stderr, "weston: cannot load %s\n", path);
			exit(1);
		}
		faces[mono][bold] = cairo_ft_font_face_create_for_ft_face(face, 0);
	}
	cairo_set_font_face(cr, faces[mono][bold]);
}
