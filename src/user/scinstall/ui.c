#include <curses.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "ui.h"
#include "dual.h"

#define MESSAGE_ROWS 8
#define MESSAGE_WIDTH 256

static SCREEN *screen;
static int top, left, height, width;
static char messages[MESSAGE_ROWS][MESSAGE_WIDTH];
static size_t message_count;
static const char *progress_label;
static size_t progress_done, progress_total;

bool
ui_open(void)
{
	if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO))
		return false;
	const char *term = getenv("TERM");
	screen = newterm(term && *term ? term : "xterm", stdout, stdin);
	if (!screen)
		return false;
	if (cbreak() == ERR || noecho() == ERR ||
	    keypad(stdscr, TRUE) == ERR || LINES < 22 || COLS < 68) {
		ui_close();
		return false;
	}
	/* Keep related controls together on large framebuffer consoles. */
	width = COLS < 96 ? COLS : 96;
	height = LINES < 28 ? LINES : 28;
	left = (COLS - width) / 2;
	top = (LINES - height) / 2;
	/* The kernel console sends CSI arrows even in xterm keypad mode. */
	define_key("\033[A", KEY_UP);
	define_key("\033[B", KEY_DOWN);
	define_key("\033[C", KEY_RIGHT);
	define_key("\033[D", KEY_LEFT);
	if (has_colors() && start_color() == OK) {
		init_pair(1, COLOR_BLACK, COLOR_CYAN);
		init_pair(2, COLOR_CYAN, COLOR_BLACK);
		init_pair(3, COLOR_YELLOW, COLOR_BLACK);
	}
	curs_set(0);
	return true;
}

bool
ui_active(void)
{
	return screen != NULL;
}

void
ui_close(void)
{
	if (screen) {
		endwin();
		delscreen(screen);
		screen = NULL;
	}
}

static void
row(int y, const char *text)
{
	mvaddnstr(top + y, left + 2, text, width - 4);
}

static void
frame(const char *title)
{
	erase();
	int bar = has_colors() ? COLOR_PAIR(1) : A_REVERSE;
	attron(bar | A_BOLD);
	mvhline(top, left, ' ', width);
	mvaddstr(top, left + 2, "Fossa64    /    System installer");
	mvaddstr(top, left + width - 13, "UEFI + GPT");
	attroff(bar | A_BOLD);
	attron(A_BOLD | COLOR_PAIR(2));
	row(2, title);
	attroff(A_BOLD | COLOR_PAIR(2));
	attron(COLOR_PAIR(2));
	mvhline(top + height - 3, left + 2, '-', width - 4);
	attroff(COLOR_PAIR(2));
}

static int
read_key(void)
{
	for (;;) {
		errno = 0;
		int key = getch();
		if (key != ERR)
			return key;
		/* The raw console times out with EAGAIN. Ncurses can also
		 * return ERR again from its input FIFO without setting errno. */
		if (errno && errno != EAGAIN && errno != EINTR)
			return ERR;
		const struct timespec pause = {.tv_nsec = 10000000};
		nanosleep(&pause, NULL);
	}
}

static bool
enter(int key)
{
	return key == '\n' || key == '\r' || key == KEY_ENTER;
}

int
ui_choose_disk(const struct disk_choice *disks, size_t count)
{
	size_t selected = 0;
	for (;;) {
		frame("1 / 4    Choose a disk");
		row(4, "Select a disk to scan its partitions and EFI boot loaders.");
		if (!count)
			row(6, "No SATA or NVMe disks available.");
		for (size_t i = 0; i < count; i++) {
			char label[128];
			snprintf(label, sizeof(label), "%s  %llu MiB  %s%s",
			    disks[i].path, disks[i].mib,
			    disks[i].writable ? "" : "[IN USE]  ", disks[i].model);
			if (i == selected)
				attron(A_REVERSE);
			row(6 + (int)i, label);
			attroff(A_REVERSE);
		}
		if (count) {
			char serial[MESSAGE_WIDTH];
			snprintf(serial, sizeof(serial), "Serial: %s",
			    disks[selected].serial[0] ? disks[selected].serial :
			    "unavailable");
			row(height - 5, serial);
			if (!disks[selected].writable)
				row(height - 4, "Disk or partition is mounted.");
		}
		row(height - 2, "Up/Down: select   Enter: inspect   Esc/Q: exit");
		refresh();

		int key = read_key();
		if (key == ERR)
			return -errno;
		if (key == 27 || key == 'q' || key == 'Q')
			return UI_DISK_CANCELLED;
		if (key == KEY_UP && selected > 0)
			selected--;
		if (key == KEY_DOWN && selected + 1 < count)
			selected++;
		if (enter(key) && count && disks[selected].writable)
			return (int)selected;
	}
}

static void
option(int y, int selected, const char *label)
{
	int highlight = has_colors() ? COLOR_PAIR(1) : A_REVERSE;
	if (selected)
		attron(highlight | A_BOLD);
	row(y, label);
	if (selected)
		attroff(highlight | A_BOLD);
}

int
ui_layout(const struct install_options *o)
{
	const struct dual_targets *t = o->targets;
	unsigned scroll = 0, total = t->count + t->menu.count;
	int erase_disk = 0;
	for (;;) {
		char text[320];
		frame("2 / 4    Installation method");
		snprintf(text, sizeof(text), "%s    %u partitions    %u EFI loaders%s",
		    o->disk, t->count, t->menu.count, t->menu.truncated ? " (limited)" : "");
		row(4, text);
		int rows = height - 17;
		if (!total)
			row(6, "No readable GPT entries. This does not mean the disk is empty.");
		for (int i = 0; i < rows && i + scroll < total; i++) {
			unsigned n = scroll + i;
			if (n < t->menu.count) {
				const struct esp_entry *e = &t->menu.entries[n];
				const char *name = esp_loader_name(e->path);
				snprintf(text, sizeof(text), "  EFI   %-23s  %s",
				    name ? name : e->rank == 4 ? "Linux kernel" : "UEFI loader", e->path);
			} else {
				const struct partition_row *part = &t->rows[n - t->menu.count];
				snprintf(text, sizeof(text), "  p%-3u  %-23s  %llu MiB",
				    part->number, part->kind, (unsigned long long)part->mib);
			}
			if (n < t->menu.count)
				attron(COLOR_PAIR(2));
			row(6 + i, text);
			attroff(COLOR_PAIR(2));
		}
		if (total > (unsigned)rows)
			row(height - 11, "PgUp / PgDn or [ ] to scroll");
		option(height - 10, !erase_disk, o->alongside ?
		    "  Install alongside    Keep existing systems  " :
		    "  Install alongside    Unavailable  ");
		if (o->alongside) {
			snprintf(text, sizeof(text), "  %s: %llu MiB EFI + %llu MiB Fossa64",
			    o->alongside == FREE_SPACE ? "Create in free space" : "Format prepared pair",
			    o->esp_mib, o->root_mib);
			row(height - 9, text);
			if (o->alongside == FREE_SPACE) {
				snprintf(text, sizeof(text), "  Starts at %llu MiB. No partitions will be resized.", o->start_mib);
				row(height - 8, text);
			} else
				row(height - 8, "  Verify both targets before formatting. Other partitions stay.");
		} else {
			row(height - 9, o->reason);
			row(height - 8, "  Free space inside a filesystem is not unallocated space.");
		}
		option(height - 6, erase_disk, "  Erase disk           Replace all partitions  ");
		attron(COLOR_PAIR(3));
		row(height - 5, "  Permanently deletes all systems and data on this disk.");
		attroff(COLOR_PAIR(3));
		row(height - 2, "Up/Down: choose   Enter: review   Esc: back");
		refresh();
		int key = read_key();
		if (key == ERR)
			return -errno;
		if (key == 27 || key == 'q')
			return BACK;
		if (key == KEY_UP)
			erase_disk = 0;
		if (key == KEY_DOWN)
			erase_disk = 1;
		if ((key == KEY_NPAGE || key == ']') && scroll + rows < total)
			scroll++;
		if ((key == KEY_PPAGE || key == '[') && scroll)
			scroll--;
		if (enter(key) && (erase_disk || o->alongside))
			return erase_disk ? ERASE : o->alongside;
	}
}

void
ui_reset(void)
{
	message_count = 0;
	ui_clear_progress();
}

static void
status(const char *title)
{
	frame(title);
	for (size_t i = 0; i < message_count; i++)
		row(4 + (int)i, messages[i]);
	if (progress_total) {
		char text[64];
		snprintf(text, sizeof(text), "%s: %u/%u (%u%%)", progress_label,
		    (unsigned)progress_done, (unsigned)progress_total,
		    (unsigned)(progress_done * 100 / progress_total));
		row(height - 4, text);
	}
}

void
ui_note(const char *text)
{
	while (*text) {
		size_t length = strcspn(text, "\n");
		if (message_count == MESSAGE_ROWS) {
			memmove(messages, messages + 1,
			    sizeof(messages) - sizeof(messages[0]));
			message_count--;
		}
		snprintf(messages[message_count++], MESSAGE_WIDTH, "%.*s",
		    (int)length, text);
		text += length;
		if (*text)
			text++;
	}
	/* The boot console does not implement terminal scrolling regions. */
	clearok(stdscr, TRUE);
	status("Installation status");
	refresh();
}

void
ui_progress(const char *label, size_t done, size_t total)
{
	progress_label = label;
	progress_done = done;
	progress_total = total;
	status("4 / 4    Installing Fossa64");
	if (total) {
		int span = width - 6;
		mvhline(top + height - 6, left + 3, '-', span);
		attron(COLOR_PAIR(2) | A_BOLD);
		mvhline(top + height - 6, left + 3, '=', (int)(done * span / total));
		attroff(COLOR_PAIR(2) | A_BOLD);
	}
	refresh();
}

void
ui_clear_progress(void)
{
	progress_total = 0;
}

int
ui_confirm(const char *phrase, enum install_mode mode)
{
	char answer[64] = {0}, prompt[96];
	size_t length = 0, overflow = 0;
	snprintf(prompt, sizeof(prompt), "Type %s:", phrase);
	curs_set(1);
	int confirmed = 0;
	bool mismatch = false;
	for (;;) {
		status("3 / 4    Review changes");
		attron(COLOR_PAIR(3));
		row(3, mode == FREE_SPACE ? "Add two partitions in unallocated space. Keep existing ones." :
		    mode == PREPARED ? "Only the two listed partitions will be erased." :
		    "All partitions on this disk will be replaced.");
		attroff(COLOR_PAIR(3));
		if (mismatch)
			row(height - 7, "That did not match. Check the target and try again.");
		attron(COLOR_PAIR(2) | A_BOLD);
		row(height - 6, prompt);
		attroff(COLOR_PAIR(2) | A_BOLD);
		row(height - 2, "Enter: confirm   Left: start over   Esc: cancel");
		row(height - 5, answer);
		move(top + height - 5, left + 2 + (int)length);
		refresh();
		int key = read_key();
		if (enter(key)) {
			if (!overflow && !strcmp(answer, phrase)) {
				confirmed = 1;
				break;
			}
			mismatch = true;
			length = overflow = 0;
			answer[0] = 0;
			continue;
		}
		if (key == ERR) {
			confirmed = -errno;
			break;
		}
		if (key == KEY_LEFT) {
			confirmed = UI_REVIEW_BACK;
			break;
		}
		if (key == 27)
			break;
		if (key == KEY_BACKSPACE || key == 127 || key == '\b') {
			if (overflow)
				overflow--;
			else if (length)
				answer[--length] = 0;
		} else if (key >= 32 && key <= 126) {
			if (length < sizeof(answer) - 1) {
				answer[length++] = (char)key;
				answer[length] = 0;
			} else
				overflow++;
		}
	}
	curs_set(0);
	return confirmed;
}

bool
ui_reboot(void)
{
	bool reboot = false;
	flushinp();
	for (;;) {
		status("Installation complete");
		row(height - 5, reboot ? "  Return to console    [ Reboot ]" :
		    "[ Return to console ]   Reboot");
		row(height - 2, "Left/Right: select   Enter: accept   Esc: exit");
		refresh();
		int key = read_key();
		if (key == ERR || key == 27 || key == 'n' || key == 'N')
			return false;
		if (key == 'y' || key == 'Y')
			return true;
		if (enter(key))
			return reboot;
		if (key == KEY_LEFT)
			reboot = false;
		if (key == KEY_RIGHT)
			reboot = true;
	}
}

void
ui_wait(void)
{
	status("Installation failed");
	row(height - 2, "Any key: return to console");
	refresh();
	(void)read_key();
}
