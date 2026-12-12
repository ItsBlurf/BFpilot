/*
 * BFpilot - version ordering shared by Payloads and Packages.
 */
#pragma once

/* Compare versions: <0 a older, 0 same, >0 a newer.
 * Leading v/V ignored; digit runs compare numerically, letter runs
 * case-insensitively; a number outranks letters; when one version ends,
 * a following letter run on the other means pre-release (older) and a
 * following number means newer (1.2 < 1.2.1, 1.2-beta < 1.2).
 * Package versions such as 01.050.000 compare as 1.50.0. */
int bfpilot_version_compare(const char *a, const char *b);
