#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""WCAG contrast helper for design-token tuning: contrast.py FG BG [FG BG ...]"""
import sys

def lum(h):
    c = [((h >> s) & 255) / 255 for s in (16, 8, 0)]
    c = [x / 12.92 if x <= 0.04045 else ((x + 0.055) / 1.055) ** 2.4 for x in c]
    return 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2]

def ratio(a, b):
    la, lb = sorted((lum(a), lum(b)), reverse=True)
    return (la + 0.05) / (lb + 0.05)

if __name__ == "__main__":
    a = sys.argv[1:]
    for i in range(0, len(a), 2):
        print(a[i], a[i + 1], round(ratio(int(a[i], 16), int(a[i + 1], 16)), 2))
