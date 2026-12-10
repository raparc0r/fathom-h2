/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Names looked up lately, kept for a while (musl keeps none, and every
 * connection asks the router again: 30 ms to a second on the H2's Wi-Fi, and a
 * router that refuses now and then costs musl its whole 5 s timeout). In the
 * player, getaddrinfo() and freeaddrinfo() go through these (--wrap), so
 * FFmpeg's connections (radio, podcasts, covers, the radio directory) use it. */
#ifndef FATHOM_DNSCACHE_H
#define FATHOM_DNSCACHE_H

#include <netdb.h>
#include <stdint.h>

typedef int (*dns_resolve_fn)(const char *node, const char *service, const struct addrinfo *hints,
                              struct addrinfo **res);
typedef void (*dns_free_fn)(struct addrinfo *ai);

/* A result younger than this is given without asking (ms) */
#define DNSCACHE_FRESH_MS 120000
/* An older one (up to this) is given at once too, and looked up again in the
 * background for the next time: the name is still the station's, and a
 * reconnect doesn't wait for the router. Past this it's asked for first. */
#define DNSCACHE_STALE_MS 3600000

/* getaddrinfo() through the cache: resolve does the real lookup. A name with a
 * numeric port and plain hints (no AI_PASSIVE, AI_NUMERICHOST, AI_CANONNAME) is
 * cached; anything else goes straight to resolve. The result is freed with
 * dnscache_freeaddrinfo(). */
int dnscache_getaddrinfo(const char *node, const char *service, const struct addrinfo *hints,
                         struct addrinfo **res, dns_resolve_fn resolve, dns_free_fn real_free);
/* freeaddrinfo(): ours freed here, anything else by real_free */
void dnscache_freeaddrinfo(struct addrinfo *ai, dns_free_fn real_free);

/* Looks up the host of a URL (http, https) in the background, so a connection
 * to it soon doesn't wait for DNS: a station about to be chosen. At most a few
 * at once; the rest dropped. */
void dnscache_prefetch_url(const char *url);

/* Everything kept forgotten: Wi-Fi joined a network or got a new address
 * (device/wifi.c). Names answered on the last network (a hotel's captive
 * portal answers every name with its own address; a name only a phone's
 * hotspot or only the home router resolves) aren't given on the next one,
 * up to DNSCACHE_FRESH_MS without asking, and an hour as the fallback when
 * the router doesn't answer. A lookup under way meanwhile isn't kept. */
void dnscache_flush(void);

/* The resolver the prefetch uses (the player: libc's own, under the wrap) */
void dnscache_use(dns_resolve_fn resolve, dns_free_fn real_free);

/* On: a lookup for either family (AF_UNSPEC, or no hints) asks for IPv4 only.
 * For a kernel without IPv6 (the H2's): musl asks for both addresses and fails
 * the whole lookup after 5 s when the IPv6 half isn't answered. The player
 * turns it on (with the wrap). */
void dnscache_ipv4_only(int on);

/* The radio, when Wi-Fi shares it (the H2's one chip): Bluetooth calling
 * headphones that don't answer holds it for the whole of its call (5 s), with
 * next to nothing of Wi-Fi's getting through, and a lookup gives up after 3 s:
 * every lookup begun in those seconds failed ("Try again"), at each start of
 * the player with the headphones of last time off. radio(since) says whether
 * it was taken since `since` (ms, the clock dnscache reads: CLOCK_MONOTONIC's
 * low 32 bits): 0, no; 1, yes, and it's free now; 2, it's taken now. A lookup
 * left unanswered (EAI_AGAIN) meanwhile, with no address from before to give,
 * waits for the radio to be free (DNSCACHE_RADIO_WAIT_MS at most) and asks
 * once more, instead of failing. NULL (the start): never. */
#define DNSCACHE_RADIO_WAIT_MS 7000
typedef int (*dns_radio_fn)(uint32_t since_ms);
void dnscache_radio(dns_radio_fn radio);
/* That wait and the second asking are for a lookup still wanted: a lookup can't be
 * interrupted (3 s without an answer), and with them it was 10 s and more before a
 * station being connected to could be left for a song, a pack's download cancelled,
 * or the player stopped (S90fathom kills it at 5 s, the library not yet closed).
 * dnscache_abort: the flag that says the connection this thread is about to open is
 * no longer wanted (set: the wait ends within 100 ms and the name isn't asked again;
 * NULL once it's open or given up). Weak: http.c and decoder.c call it where it's
 * linked (the player), as they do netclock's. dnscache_hurry: the player is
 * stopping, for every thread, from now on. */
void dnscache_abort(const volatile int *flag) __attribute__((weak));
void dnscache_hurry(void);

/* tests: the clock (ms) instead of CLOCK_MONOTONIC (NULL: the real one), and
 * everything forgotten */
void dnscache_test_clock(uint32_t (*now)(void));
void dnscache_test_reset(void);
int  dnscache_test_idle(void);   /* tests: nothing is being looked up in the background */

#endif
