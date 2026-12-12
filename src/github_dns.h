/*
 * BFpilot - optional GitHub-only DNS lookup (MIT).
 *
 * Consoles often have their DNS set to 127.0.0.1 to keep Sony's servers
 * away. When the user turns this setting on and the console's own lookup of
 * a GitHub download host fails, BFpilot asks a public DNS server for that one
 * host name. Every other name keeps using the console's DNS. HTTPS
 * certificates are still verified, so a wrong answer cannot pose as GitHub.
 */
#pragma once

#include <stddef.h>

/* Is this lowercase host one the setting may look up? */
int bfpilot_github_dns_host(const char *host);

/* The saved setting (default off). */
int bfpilot_github_dns_enabled(void);
int bfpilot_github_dns_set(int enabled);

/* Ask the public DNS servers for host's IPv4 address. host must pass
 * bfpilot_github_dns_host. Returns 0 and the dotted address, else -errno. */
int bfpilot_github_dns_lookup(const char *host, char *ip, size_t size);

/* Last lookup for the Settings view: "" when none. */
void bfpilot_github_dns_last(char *text, size_t size);
