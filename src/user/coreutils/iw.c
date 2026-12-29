#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>
#include <sys/sysctl.h>
#include <mbedtls/pkcs5.h>
#include <mbedtls/platform_util.h>
#include "abi/wlan.h"
#include "abi/inet.h"

static int password(struct wlan_request *r)
{
	struct termios saved, raw;
	unsigned char pass[64], c;
	size_t n = 0;
	int result = -1;
	if (tcgetattr(0, &saved))
		return -1;
	raw = saved;
	raw.c_lflag &= ~(ECHO | ICANON | ISIG);
	raw.c_cc[VMIN] = 1;
	raw.c_cc[VTIME] = 0;
	if (tcsetattr(0, TCSANOW, &raw))
		return -1;
	fputs("WPA2 passphrase: ", stderr);
	for (;;) {
		// native raw console reads periodically return EAGAIN while idle
		ssize_t got = read(STDIN_FILENO, &c, 1);
		if (got < 0 && (errno == EAGAIN || errno == EINTR))
			continue;
		if (got != 1)
			break;
		if (c == '\r' || c == '\n') {
			if (n >= 8 && n <= 63)
				result = mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA1,
				    pass, n, r->ssid, r->length, 4096, 32, r->pmk);
			break;
		}
		if (c == 3 || c == 4)
			break;
		if (c == 8 || c == 127) {
			if (n) n--;
		} else if (c >= 32 && c < 127 && n < sizeof(pass))
			pass[n++] = c;
	}
	mbedtls_platform_zeroize(pass, sizeof(pass));
	if (tcsetattr(0, TCSANOW, &saved))
		result = -1;
	fputc('\n', stderr);
	return result;
}

static void mac(const uint8_t *m)
{
	printf("%02x:%02x:%02x:%02x:%02x:%02x", m[0],m[1],m[2],m[3],m[4],m[5]);
}

static void show(const struct wlan_ap *ap, int restricted)
{
	mac(ap->bssid);
	printf("  ch %-3u  -%u dBm  %-11s ", ap->channel, ap->energy,
	    ap->security == WLAN_OPEN ? "open" : ap->security == WLAN_PSK ?
	    "WPA2-PSK" : "unsupported");
	if (restricted) printf("[restricted] ");
	if (!ap->length) printf("<hidden>");
	for (size_t i = 0; i < ap->length; i++) {
		uint8_t c = ap->ssid[i];
		if (c < 32 || c >= 127) printf("\\x%02x", c);
		else putchar(c);
	}
	putchar('\n');
}

static void restriction(const struct wlan_status *out)
{
	static const char *const reason[] = {
		[WLAN_CH_DISABLED] = "disabled by firmware",
		[WLAN_CH_PASSIVE] = "passive only",
		[WLAN_CH_RADAR] = "DFS required",
		[WLAN_CH_UNSUPPORTED] = "unsupported channel or regulatory profile",
		[WLAN_CH_PENDING] = "firmware regulatory profile unavailable"
	};
	const struct wlan_channels *c = &out->channels;
	fprintf(stderr, "iw: channel restricted (ch %u", out->current.channel);
	if (c->reason && c->reason < sizeof(reason)/sizeof(*reason))
		fprintf(stderr, ", %s", reason[c->reason]);
	if (c->country[0])
		fprintf(stderr, ", country %c%c", c->country[0], c->country[1]);
	if (c->reason != WLAN_CH_PENDING)
		fprintf(stderr, ", flags 0x%02x", c->flags);
	fputs(")\n", stderr);
}

int main(int argc, char **argv)
{
	struct wlan_request req = {0};
	struct wlan_status out;
	size_t size = sizeof(out);
	if (argc > 1 && !strcmp(argv[1], "wlan0")) { argc--; argv++; }
	const char *cmd = argc > 1 ? argv[1] : "status";
	if (argc <= 2 && (!strcmp(cmd, "status") || !strcmp(cmd, "link") ||
	    !strcmp(cmd, "dev") || !strcmp(cmd, "list"))) {
		req.action = WLAN_STATUS;
	} else if (argc == 2 && !strcmp(cmd, "scan")) req.action = WLAN_SCAN;
	else if (argc == 2 && !strcmp(cmd, "disconnect")) req.action = WLAN_DISCONNECT;
	else if ((argc == 3 || (argc == 4 && !strcmp(argv[3], "open"))) &&
	    !strcmp(cmd, "connect") && *argv[2] && strlen(argv[2]) <= 32) {
		req.action = WLAN_CONNECT;
		req.length = strlen(argv[2]);
		memcpy(req.ssid, argv[2], req.length);
		req.security = argc == 4 ? WLAN_OPEN : WLAN_PSK;
	} else {
		fputs("usage: iw [wlan0] status|list|scan|connect SSID [open]|disconnect\n", stderr);
		return 2;
	}
	if (req.action && geteuid()) {
		fputs("iw: use doas iw for scan, connect or disconnect\n", stderr);
		return 1;
	}
	if (req.security == WLAN_PSK && password(&req)) {
		mbedtls_platform_zeroize(&req, sizeof(req));
		fputs("iw: need a terminal and an 8-63 character passphrase\n", stderr);
		return 1;
	}
	int rc = sysctlbyname("net.wlan", &out, &size, req.action ? &req : NULL,
	    req.action ? sizeof(req) : 0);
	mbedtls_platform_zeroize(req.pmk, sizeof(req.pmk));
	if (rc < 0) { perror("iw: wlan0 (boot with iwl-wlan)"); return 1; }
	if (size != sizeof(out) || out.count > WLAN_MAX_AP) return 1;
	if (out.result) {
		static const char *errors[] = {"ok","busy","radio unavailable","no matching AP",
		    "scan failed","firmware configuration failed","authentication failed",
		    "association failed","WPA2 handshake failed","TX failed","entropy unavailable",
		    "channel restricted"};
		if (out.result == WLAN_RESTRICTED && out.current.channel && !out.mgmt_failure) {
			restriction(&out);
			return 1;
		}
		fprintf(stderr, "iw: %s",
		    out.result < sizeof(errors)/sizeof(*errors) ? errors[out.result] : "unknown error");
		if (out.last_command && out.result != WLAN_RESTRICTED)
			fprintf(stderr, " (last command 0x%04x)", out.last_command);
		fputc('\n', stderr);
		if (out.mgmt_failure) {
			static const char *const reasons[] = {"ok", "TX completion timeout",
			    "TX failed", "radio fault", "AP rejected request",
			    "link lost", "no AP response after TX",
			    "session start timeout", "session not granted"};
			fprintf(stderr, "iw: ch %u %s (%s status 0x%04x)\n",
			    out.current.channel, out.mgmt_failure < sizeof(reasons)/sizeof(*reasons) ?
			    reasons[out.mgmt_failure] : "unknown failure",
			    out.mgmt_failure == WLAN_MGMT_REJECTED ? "AP" : "TX", out.mgmt_status);
			if (out.mgmt_failure==WLAN_MGMT_TX_TIMEOUT)
				fprintf(stderr, "iw: TX queue/next=%u/%u events=%u last=%u/%u bytes=%u\n",
				    out.trace.queue, out.trace.next, out.trace.events,
				    out.trace.reported_queue, out.trace.reported_next, out.trace.length);
		}
		return 1;
	}
	printf("wlan0  ");
	mac(out.mac);
	if (out.channels.country[0])
		printf("  country %c%c", out.channels.country[0], out.channels.country[1]);
	printf("  %s  TX %llu RX %llu\n", out.state == WLAN_JOINED ? "connected" :
	    out.state == WLAN_IDLE ? "idle" : "fault", (unsigned long long)out.tx,
	    (unsigned long long)out.rx);
	if (out.state == WLAN_JOINED) show(&out.current, 0);
	if (req.action == WLAN_SCAN || !strcmp(cmd, "list"))
		for (size_t i = 0; i < out.count; i++)
			show(&out.aps[i], out.channels.restricted[i/8] & (1U << (i%8)));
	if (req.action == WLAN_CONNECT) {
		for (int i = 0; i < 15; i++) {
			struct os_ipv4_config cfg;
			size = sizeof(cfg);
			if (!sysctlbyname("net.inet.ip.config", &cfg, &size, NULL, 0)) {
				printf("DHCP %u.%u.%u.%u\n", cfg.address[0], cfg.address[1],
				    cfg.address[2], cfg.address[3]);
				return 0;
			}
			sleep(1);
		}
		fputs("iw: associated, DHCP pending (check ifconfig)\n", stderr);
		return 1;
	}
	return out.state == WLAN_FAULT;
}
