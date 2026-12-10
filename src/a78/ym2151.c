/* Copyright (c) 1997-2002 Jarek Burczynski, Ernesto Corvi; 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
// Ported to C from MAME's ym2151.cpp as A7800 has it (Jarek Burczynski's YM2151 emulator), with
// its timers counted in chip clocks.
#include "ym2151.h"
#include "common/state.h"

#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define FREQ_SH 16
#define EG_SH 16
#define LFO_SH 10
#define FREQ_MASK ((1 << FREQ_SH) - 1)
#define ENV_BITS 10
#define ENV_LEN (1 << ENV_BITS)
#define ENV_STEP (128.0 / ENV_LEN)
#define MAX_ATT_INDEX (ENV_LEN - 1)
#define MIN_ATT_INDEX 0

enum { EG_OFF, EG_REL, EG_SUS, EG_DEC, EG_ATT };
enum { RATE_STEPS = 8, TL_RES_LEN = 256, TL_TAB_LEN = 13 * 2 * TL_RES_LEN, SIN_BITS = 10, SIN_LEN = 1 << SIN_BITS,
	SIN_MASK = SIN_LEN - 1 };
#define ENV_QUIET (TL_TAB_LEN >> 3)

// Where an operator's output goes: the next operators' modulation inputs, the one-sample delay,
// or a channel's output
enum { TO_M2, TO_C1, TO_C2, TO_MEM, TO_CHANNEL, TO_SLOTS = TO_CHANNEL + 8, TO_SPLIT = -1 };

static const uint8_t egInc[19*RATE_STEPS] = {
	/*cycle:0 1  2 3  4 5  6 7*/

	/* 0 */ 0,1, 0,1, 0,1, 0,1, /* rates 00..11 0 (increment by 0 or 1) */
	/* 1 */ 0,1, 0,1, 1,1, 0,1, /* rates 00..11 1 */
	/* 2 */ 0,1, 1,1, 0,1, 1,1, /* rates 00..11 2 */
	/* 3 */ 0,1, 1,1, 1,1, 1,1, /* rates 00..11 3 */

	/* 4 */ 1,1, 1,1, 1,1, 1,1, /* rate 12 0 (increment by 1) */
	/* 5 */ 1,1, 1,2, 1,1, 1,2, /* rate 12 1 */
	/* 6 */ 1,2, 1,2, 1,2, 1,2, /* rate 12 2 */
	/* 7 */ 1,2, 2,2, 1,2, 2,2, /* rate 12 3 */

	/* 8 */ 2,2, 2,2, 2,2, 2,2, /* rate 13 0 (increment by 2) */
	/* 9 */ 2,2, 2,4, 2,2, 2,4, /* rate 13 1 */
	/*10 */ 2,4, 2,4, 2,4, 2,4, /* rate 13 2 */
	/*11 */ 2,4, 4,4, 2,4, 4,4, /* rate 13 3 */

	/*12 */ 4,4, 4,4, 4,4, 4,4, /* rate 14 0 (increment by 4) */
	/*13 */ 4,4, 4,8, 4,4, 4,8, /* rate 14 1 */
	/*14 */ 4,8, 4,8, 4,8, 4,8, /* rate 14 2 */
	/*15 */ 4,8, 8,8, 4,8, 8,8, /* rate 14 3 */

	/*16 */ 8,8, 8,8, 8,8, 8,8, /* rates 15 0, 15 1, 15 2, 15 3 (increment by 8) */
	/*17 */ 16,16,16,16,16,16,16,16, /* rates 15 2, 15 3 for attack */
	/*18 */ 0,0, 0,0, 0,0, 0,0, /* infinity rates for attack and decay(s) */};

#define O(a) ((a) * RATE_STEPS)

static const uint8_t egRateSelect[32+64+32] = {   /* Envelope Generator rates (32 + 64 rates + 32 RKS) */
	/* 32 dummy (infinite time) rates */
	O(18),O(18),O(18),O(18),O(18),O(18),O(18),O(18),
	O(18),O(18),O(18),O(18),O(18),O(18),O(18),O(18),
	O(18),O(18),O(18),O(18),O(18),O(18),O(18),O(18),
	O(18),O(18),O(18),O(18),O(18),O(18),O(18),O(18),

	/* rates 00-11 */
	O( 0),O( 1),O( 2),O( 3),
	O( 0),O( 1),O( 2),O( 3),
	O( 0),O( 1),O( 2),O( 3),
	O( 0),O( 1),O( 2),O( 3),
	O( 0),O( 1),O( 2),O( 3),
	O( 0),O( 1),O( 2),O( 3),
	O( 0),O( 1),O( 2),O( 3),
	O( 0),O( 1),O( 2),O( 3),
	O( 0),O( 1),O( 2),O( 3),
	O( 0),O( 1),O( 2),O( 3),
	O( 0),O( 1),O( 2),O( 3),
	O( 0),O( 1),O( 2),O( 3),

	/* rate 12 */
	O( 4),O( 5),O( 6),O( 7),

	/* rate 13 */
	O( 8),O( 9),O(10),O(11),

	/* rate 14 */
	O(12),O(13),O(14),O(15),

	/* rate 15 */
	O(16),O(16),O(16),O(16),

	/* 32 dummy rates (same as 15 3) */
	O(16),O(16),O(16),O(16),O(16),O(16),O(16),O(16),
	O(16),O(16),O(16),O(16),O(16),O(16),O(16),O(16),
	O(16),O(16),O(16),O(16),O(16),O(16),O(16),O(16),
	O(16),O(16),O(16),O(16),O(16),O(16),O(16),O(16)};

#undef O

#define O(a) (a)

static const uint8_t egRateShift[32+64+32] = {    /* Envelope Generator counter shifts (32 + 64 rates + 32 RKS) */
	/* 32 infinite time rates */
	O(0),O(0),O(0),O(0),O(0),O(0),O(0),O(0),
	O(0),O(0),O(0),O(0),O(0),O(0),O(0),O(0),
	O(0),O(0),O(0),O(0),O(0),O(0),O(0),O(0),
	O(0),O(0),O(0),O(0),O(0),O(0),O(0),O(0),

	/* rates 00-11 */
	O(11),O(11),O(11),O(11),
	O(10),O(10),O(10),O(10),
	O( 9),O( 9),O( 9),O( 9),
	O( 8),O( 8),O( 8),O( 8),
	O( 7),O( 7),O( 7),O( 7),
	O( 6),O( 6),O( 6),O( 6),
	O( 5),O( 5),O( 5),O( 5),
	O( 4),O( 4),O( 4),O( 4),
	O( 3),O( 3),O( 3),O( 3),
	O( 2),O( 2),O( 2),O( 2),
	O( 1),O( 1),O( 1),O( 1),
	O( 0),O( 0),O( 0),O( 0),

	/* rate 12 */
	O( 0),O( 0),O( 0),O( 0),

	/* rate 13 */
	O( 0),O( 0),O( 0),O( 0),

	/* rate 14 */
	O( 0),O( 0),O( 0),O( 0),

	/* rate 15 */
	O( 0),O( 0),O( 0),O( 0),

	/* 32 dummy rates (same as 15 3) */
	O( 0),O( 0),O( 0),O( 0),O( 0),O( 0),O( 0),O( 0),
	O( 0),O( 0),O( 0),O( 0),O( 0),O( 0),O( 0),O( 0),
	O( 0),O( 0),O( 0),O( 0),O( 0),O( 0),O( 0),O( 0),
	O( 0),O( 0),O( 0),O( 0),O( 0),O( 0),O( 0),O( 0)};

#undef O

static const uint32_t dt2Tab[4] = { 0, 384, 500, 608};

static const uint8_t dt1Tab[4*32] = { /* 4*32 DT1 values */
/* DT1=0 */
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,

/* DT1=1 */
	0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2,
	2, 3, 3, 3, 4, 4, 4, 5, 5, 6, 6, 7, 8, 8, 8, 8,

/* DT1=2 */
	1, 1, 1, 1, 2, 2, 2, 2, 2, 3, 3, 3, 4, 4, 4, 5,
	5, 6, 6, 7, 8, 8, 9,10,11,12,13,14,16,16,16,16,

/* DT1=3 */
	2, 2, 2, 2, 2, 3, 3, 3, 4, 4, 4, 5, 5, 6, 6, 7,
	8, 8, 9,10,11,12,13,14,16,17,19,20,22,22,22,22};

static const uint16_t phaseIncRom[768] = {
	1299,1300,1301,1302,1303,1304,1305,1306,1308,1309,1310,1311,1313,1314,1315,1316,
	1318,1319,1320,1321,1322,1323,1324,1325,1327,1328,1329,1330,1332,1333,1334,1335,
	1337,1338,1339,1340,1341,1342,1343,1344,1346,1347,1348,1349,1351,1352,1353,1354,
	1356,1357,1358,1359,1361,1362,1363,1364,1366,1367,1368,1369,1371,1372,1373,1374,
	1376,1377,1378,1379,1381,1382,1383,1384,1386,1387,1388,1389,1391,1392,1393,1394,
	1396,1397,1398,1399,1401,1402,1403,1404,1406,1407,1408,1409,1411,1412,1413,1414,
	1416,1417,1418,1419,1421,1422,1423,1424,1426,1427,1429,1430,1431,1432,1434,1435,
	1437,1438,1439,1440,1442,1443,1444,1445,1447,1448,1449,1450,1452,1453,1454,1455,
	1458,1459,1460,1461,1463,1464,1465,1466,1468,1469,1471,1472,1473,1474,1476,1477,
	1479,1480,1481,1482,1484,1485,1486,1487,1489,1490,1492,1493,1494,1495,1497,1498,
	1501,1502,1503,1504,1506,1507,1509,1510,1512,1513,1514,1515,1517,1518,1520,1521,
	1523,1524,1525,1526,1528,1529,1531,1532,1534,1535,1536,1537,1539,1540,1542,1543,
	1545,1546,1547,1548,1550,1551,1553,1554,1556,1557,1558,1559,1561,1562,1564,1565,
	1567,1568,1569,1570,1572,1573,1575,1576,1578,1579,1580,1581,1583,1584,1586,1587,
	1590,1591,1592,1593,1595,1596,1598,1599,1601,1602,1604,1605,1607,1608,1609,1610,
	1613,1614,1615,1616,1618,1619,1621,1622,1624,1625,1627,1628,1630,1631,1632,1633,
	1637,1638,1639,1640,1642,1643,1645,1646,1648,1649,1651,1652,1654,1655,1656,1657,
	1660,1661,1663,1664,1666,1667,1669,1670,1672,1673,1675,1676,1678,1679,1681,1682,
	1685,1686,1688,1689,1691,1692,1694,1695,1697,1698,1700,1701,1703,1704,1706,1707,
	1709,1710,1712,1713,1715,1716,1718,1719,1721,1722,1724,1725,1727,1728,1730,1731,
	1734,1735,1737,1738,1740,1741,1743,1744,1746,1748,1749,1751,1752,1754,1755,1757,
	1759,1760,1762,1763,1765,1766,1768,1769,1771,1773,1774,1776,1777,1779,1780,1782,
	1785,1786,1788,1789,1791,1793,1794,1796,1798,1799,1801,1802,1804,1806,1807,1809,
	1811,1812,1814,1815,1817,1819,1820,1822,1824,1825,1827,1828,1830,1832,1833,1835,
	1837,1838,1840,1841,1843,1845,1846,1848,1850,1851,1853,1854,1856,1858,1859,1861,
	1864,1865,1867,1868,1870,1872,1873,1875,1877,1879,1880,1882,1884,1885,1887,1888,
	1891,1892,1894,1895,1897,1899,1900,1902,1904,1906,1907,1909,1911,1912,1914,1915,
	1918,1919,1921,1923,1925,1926,1928,1930,1932,1933,1935,1937,1939,1940,1942,1944,
	1946,1947,1949,1951,1953,1954,1956,1958,1960,1961,1963,1965,1967,1968,1970,1972,
	1975,1976,1978,1980,1982,1983,1985,1987,1989,1990,1992,1994,1996,1997,1999,2001,
	2003,2004,2006,2008,2010,2011,2013,2015,2017,2019,2021,2022,2024,2026,2028,2029,
	2032,2033,2035,2037,2039,2041,2043,2044,2047,2048,2050,2052,2054,2056,2058,2059,
	2062,2063,2065,2067,2069,2071,2073,2074,2077,2078,2080,2082,2084,2086,2088,2089,
	2092,2093,2095,2097,2099,2101,2103,2104,2107,2108,2110,2112,2114,2116,2118,2119,
	2122,2123,2125,2127,2129,2131,2133,2134,2137,2139,2141,2142,2145,2146,2148,2150,
	2153,2154,2156,2158,2160,2162,2164,2165,2168,2170,2172,2173,2176,2177,2179,2181,
	2185,2186,2188,2190,2192,2194,2196,2197,2200,2202,2204,2205,2208,2209,2211,2213,
	2216,2218,2220,2222,2223,2226,2227,2230,2232,2234,2236,2238,2239,2242,2243,2246,
	2249,2251,2253,2255,2256,2259,2260,2263,2265,2267,2269,2271,2272,2275,2276,2279,
	2281,2283,2285,2287,2288,2291,2292,2295,2297,2299,2301,2303,2304,2307,2308,2311,
	2315,2317,2319,2321,2322,2325,2326,2329,2331,2333,2335,2337,2338,2341,2342,2345,
	2348,2350,2352,2354,2355,2358,2359,2362,2364,2366,2368,2370,2371,2374,2375,2378,
	2382,2384,2386,2388,2389,2392,2393,2396,2398,2400,2402,2404,2407,2410,2411,2414,
	2417,2419,2421,2423,2424,2427,2428,2431,2433,2435,2437,2439,2442,2445,2446,2449,
	2452,2454,2456,2458,2459,2462,2463,2466,2468,2470,2472,2474,2477,2480,2481,2484,
	2488,2490,2492,2494,2495,2498,2499,2502,2504,2506,2508,2510,2513,2516,2517,2520,
	2524,2526,2528,2530,2531,2534,2535,2538,2540,2542,2544,2546,2549,2552,2553,2556,
	2561,2563,2565,2567,2568,2571,2572,2575,2577,2579,2581,2583,2586,2589,2590,2593};

static const uint8_t lfoNoiseWaveform[256] = {
	0xFF,0xEE,0xD3,0x80,0x58,0xDA,0x7F,0x94,0x9E,0xE3,0xFA,0x00,0x4D,0xFA,0xFF,0x6A,
	0x7A,0xDE,0x49,0xF6,0x00,0x33,0xBB,0x63,0x91,0x60,0x51,0xFF,0x00,0xD8,0x7F,0xDE,
	0xDC,0x73,0x21,0x85,0xB2,0x9C,0x5D,0x24,0xCD,0x91,0x9E,0x76,0x7F,0x20,0xFB,0xF3,
	0x00,0xA6,0x3E,0x42,0x27,0x69,0xAE,0x33,0x45,0x44,0x11,0x41,0x72,0x73,0xDF,0xA2,

	0x32,0xBD,0x7E,0xA8,0x13,0xEB,0xD3,0x15,0xDD,0xFB,0xC9,0x9D,0x61,0x2F,0xBE,0x9D,
	0x23,0x65,0x51,0x6A,0x84,0xF9,0xC9,0xD7,0x23,0xBF,0x65,0x19,0xDC,0x03,0xF3,0x24,
	0x33,0xB6,0x1E,0x57,0x5C,0xAC,0x25,0x89,0x4D,0xC5,0x9C,0x99,0x15,0x07,0xCF,0xBA,
	0xC5,0x9B,0x15,0x4D,0x8D,0x2A,0x1E,0x1F,0xEA,0x2B,0x2F,0x64,0xA9,0x50,0x3D,0xAB,

	0x50,0x77,0xE9,0xC0,0xAC,0x6D,0x3F,0xCA,0xCF,0x71,0x7D,0x80,0xA6,0xFD,0xFF,0xB5,
	0xBD,0x6F,0x24,0x7B,0x00,0x99,0x5D,0xB1,0x48,0xB0,0x28,0x7F,0x80,0xEC,0xBF,0x6F,
	0x6E,0x39,0x90,0x42,0xD9,0x4E,0x2E,0x12,0x66,0xC8,0xCF,0x3B,0x3F,0x10,0x7D,0x79,
	0x00,0xD3,0x1F,0x21,0x93,0x34,0xD7,0x19,0x22,0xA2,0x08,0x20,0xB9,0xB9,0xEF,0x51,

	0x99,0xDE,0xBF,0xD4,0x09,0x75,0xE9,0x8A,0xEE,0xFD,0xE4,0x4E,0x30,0x17,0xDF,0xCE,
	0x11,0xB2,0x28,0x35,0xC2,0x7C,0x64,0xEB,0x91,0x5F,0x32,0x0C,0x6E,0x00,0xF9,0x92,
	0x19,0xDB,0x8F,0xAB,0xAE,0xD6,0x12,0xC4,0x26,0x62,0xCE,0xCC,0x0A,0x03,0xE7,0xDD,
	0xE2,0x4D,0x8A,0xA6,0x46,0x95,0x0F,0x8F,0xF5,0x15,0x97,0x32,0xD4,0x28,0x1E,0x55};

// Tables made once from the ones above
static int tlTab[TL_TAB_LEN];
static unsigned sinTab[SIN_LEN];
static uint32_t d1lTab[16];
static uint32_t freqTab[11 * 768];
static int32_t dt1Freq[8 * 32];
static uint32_t noiseTab[32];
static bool tablesMade;

static void makeTables(void) {
	if (tablesMade) {
		return;
	}
	for (int x = 0; x < TL_RES_LEN; x++) {
		double m = floor(1 << 16) / pow(2, (x + 1) * (ENV_STEP / 4.0) / 8.0);
		int n = (int) m;
		n >>= 4;
		n = n & 1 ? (n >> 1) + 1 : n >> 1;
		n <<= 2;
		tlTab[x * 2] = n;
		tlTab[x * 2 + 1] = -n;
		for (int i = 1; i < 13; i++) {
			tlTab[x * 2 + i * 2 * TL_RES_LEN] = tlTab[x * 2] >> i;
			tlTab[x * 2 + 1 + i * 2 * TL_RES_LEN] = -tlTab[x * 2 + i * 2 * TL_RES_LEN];
		}
	}
	for (int i = 0; i < SIN_LEN; i++) {
		double m = sin((i * 2 + 1) * M_PI / SIN_LEN);
		double o = 8 * log(1.0 / fabs(m)) / log(2.0);
		o = o / (ENV_STEP / 4);
		int n = (int) (2.0 * o);
		n = n & 1 ? (n >> 1) + 1 : n >> 1;
		sinTab[i] = n * 2 + (m >= 0.0 ? 0 : 1);
	}
	for (int i = 0; i < 16; i++) {
		d1lTab[i] = (uint32_t) ((i != 15 ? i : i + 16) * (4.0 / ENV_STEP));
	}
	for (int i = 0; i < 768; i++) {
		freqTab[768 + 2 * 768 + i] = (phaseIncRom[i] << (FREQ_SH - 10)) & 0xffffffc0;
		for (int j = 0; j < 2; j++) {
			freqTab[768 + j * 768 + i] = (freqTab[768 + 2 * 768 + i] >> (2 - j)) & 0xffffffc0;
		}
		for (int j = 3; j < 8; j++) {
			freqTab[768 + j * 768 + i] = freqTab[768 + 2 * 768 + i] << (j - 2);
		}
	}
	for (int i = 0; i < 768; i++) {
		freqTab[i] = freqTab[768];
	}
	for (int j = 8; j < 10; j++) {
		for (int i = 0; i < 768; i++) {
			freqTab[768 + j * 768 + i] = freqTab[768 + 8 * 768 - 1];
		}
	}
	for (int j = 0; j < 4; j++) {
		for (int i = 0; i < 32; i++) {
			dt1Freq[j * 32 + i] = (dt1Tab[j * 32 + i] * SIN_LEN) >> (20 - FREQ_SH);
			dt1Freq[(j + 4) * 32 + i] = -dt1Freq[j * 32 + i];
		}
	}
	for (int i = 0; i < 32; i++) {
		int j = i != 31 ? i : 30;
		j = 32 - j;
		j = (int) (65536.0 / (double) (j * 32.0));
		noiseTab[i] = (uint32_t) j * 64;
	}
	tablesMade = true;
}

static void keyOn(struct Ym2151Operator* op, uint32_t keySet, uint32_t egCnt) {
	if (!op->key) {
		op->phase = 0;
		op->state = EG_ATT;
		op->volume += (~op->volume * (egInc[op->egSelAr + ((egCnt >> op->egShAr) & 7)])) >> 4;
		if (op->volume <= MIN_ATT_INDEX) {
			op->volume = MIN_ATT_INDEX;
			op->state = EG_DEC;
		}
	}
	op->key |= keySet;
}

static void keyOff(struct Ym2151Operator* op, uint32_t keySet) {
	if (op->key) {
		op->key &= ~keySet;
		if (!op->key && op->state > EG_REL) {
			op->state = EG_REL;
		}
	}
}

static void setConnect(struct Ym2151Operator* om1, int channel, int v) {
	struct Ym2151Operator* om2 = om1 + 1;
	struct Ym2151Operator* oc1 = om1 + 2;
	int out = TO_CHANNEL + channel;
	switch (v & 7) {
	case 0:
		om1->connect = TO_C1, oc1->connect = TO_MEM, om2->connect = TO_C2, om1->memConnect = TO_M2;
		break;
	case 1:
		om1->connect = TO_MEM, oc1->connect = TO_MEM, om2->connect = TO_C2, om1->memConnect = TO_M2;
		break;
	case 2:
		om1->connect = TO_C2, oc1->connect = TO_MEM, om2->connect = TO_C2, om1->memConnect = TO_M2;
		break;
	case 3:
		om1->connect = TO_C1, oc1->connect = TO_MEM, om2->connect = TO_C2, om1->memConnect = TO_C2;
		break;
	case 4:
		om1->connect = TO_C1, oc1->connect = out, om2->connect = TO_C2, om1->memConnect = TO_MEM;
		break;
	case 5:
		om1->connect = TO_SPLIT, oc1->connect = out, om2->connect = out, om1->memConnect = TO_M2;
		break;
	case 6:
		om1->connect = TO_C1, oc1->connect = out, om2->connect = out, om1->memConnect = TO_MEM;
		break;
	case 7:
		om1->connect = out, oc1->connect = out, om2->connect = out, om1->memConnect = TO_MEM;
		break;
	}
}

static void rates(struct Ym2151Operator* op) {
	uint32_t v = op->kc >> op->ks;
	if (op->ar + v < 32 + 62) {
		op->egShAr = egRateShift[op->ar + v];
		op->egSelAr = egRateSelect[op->ar + v];
	} else {
		op->egShAr = 0;
		op->egSelAr = 17 * RATE_STEPS;
	}
	op->egShD1r = egRateShift[op->d1r + v];
	op->egSelD1r = egRateSelect[op->d1r + v];
	op->egShD2r = egRateShift[op->d2r + v];
	op->egSelD2r = egRateSelect[op->d2r + v];
	op->egShRr = egRateShift[op->rr + v];
	op->egSelRr = egRateSelect[op->rr + v];
}

static uint32_t opFreq(const struct Ym2151Operator* op, uint32_t kcIndex) {
	return ((freqTab[kcIndex + op->dt2] + op->dt1) * op->mul) >> 1;
}

static void writeReg(struct Ym2151* y, int r, int v) {
	struct Ym2151Operator* op = &y->op[(r & 0x07) * 4 + ((r & 0x18) >> 3)];
	r &= 0xff;
	v &= 0xff;
	switch (r & 0xe0) {
	case 0x00:
		switch (r) {
		case 0x01:
			y->test = (uint8_t) v;
			if (v & 2) {
				y->lfoPhase = 0;
			}
			break;
		case 0x08: {
			static const uint8_t masks[4] = { 0x08, 0x20, 0x10, 0x40 };
			struct Ym2151Operator* ch = &y->op[(v & 7) * 4];
			for (int i = 0; i < 4; i++) {
				if (v & masks[i]) {
					keyOn(&ch[i], 1, y->egCnt);
				} else {
					keyOff(&ch[i], 1);
				}
			}
			break;
		}
		case 0x0f:
			y->noise = (uint32_t) v;
			y->noiseF = noiseTab[v & 0x1f];
			break;
		case 0x10:
			y->timerAIndex = (y->timerAIndex & 0x003) | (uint32_t) v << 2;
			break;
		case 0x11:
			y->timerAIndex = (y->timerAIndex & 0x3fc) | (v & 3);
			break;
		case 0x12:
			y->timerBIndex = (uint32_t) v;
			break;
		case 0x14:
			y->irqEnable = (uint32_t) v;
			if (v & 0x10) {
				y->status &= ~1u;
			}
			if (v & 0x20) {
				y->status &= ~2u;
			}
			// A timer already running keeps its count: the new period is taken when it overflows
			if (v & 0x02) {
				if (!y->timerBLeft) {
					y->timerBLeft = 1024 * (256 - y->timerBIndex);
				}
			} else {
				y->timerBLeft = 0;
			}
			if (v & 0x01) {
				if (!y->timerALeft) {
					y->timerALeft = 64 * (1024 - y->timerAIndex);
				}
			} else {
				y->timerALeft = 0;
			}
			break;
		case 0x18:
			y->lfoOverflow = (1u << ((15 - (v >> 4)) + 3)) * (1u << LFO_SH);
			y->lfoCounterAdd = 0x10 + (v & 0x0f);
			break;
		case 0x19:
			if (v & 0x80) {
				y->pmd = (int8_t) (v & 0x7f);
			} else {
				y->amd = (uint8_t) (v & 0x7f);
			}
			break;
		case 0x1b:
			y->ct = (uint8_t) (v >> 6);
			y->lfoWsel = v & 3;
			break;
		}
		break;
	case 0x20:
		op = &y->op[(r & 7) * 4];
		switch (r & 0x18) {
		case 0x00:
			op->fbShift = (v >> 3) & 7 ? ((v >> 3) & 7) + 6 : 0;
			y->pan[(r & 7) * 2] = v & 0x40 ? ~0u : 0;
			y->pan[(r & 7) * 2 + 1] = v & 0x80 ? ~0u : 0;
			y->connect[r & 7] = v & 7;
			setConnect(op, r & 7, v & 7);
			break;
		case 0x08:
			v &= 0x7f;
			if ((uint32_t) v != op->kc) {
				uint32_t kcChannel = (uint32_t) (v - (v >> 2)) * 64 + 768;
				kcChannel |= op->kcIndex & 63;
				for (int i = 0; i < 4; i++) {
					op[i].kc = (uint32_t) v;
					op[i].kcIndex = kcChannel;
				}
				uint32_t kc = (uint32_t) v >> 2;
				for (int i = 0; i < 4; i++) {
					op[i].dt1 = dt1Freq[op[i].dt1Index + kc];
					op[i].freq = opFreq(&op[i], kcChannel);
				}
				for (int i = 0; i < 4; i++) {
					rates(&op[i]);
				}
			}
			break;
		case 0x10:
			v >>= 2;
			if ((uint32_t) v != (op->kcIndex & 63)) {
				uint32_t kcChannel = (uint32_t) v | (op->kcIndex & ~63u);
				for (int i = 0; i < 4; i++) {
					op[i].kcIndex = kcChannel;
				}
				for (int i = 0; i < 4; i++) {
					op[i].freq = opFreq(&op[i], kcChannel);
				}
			}
			break;
		case 0x18:
			op->pms = (v >> 4) & 7;
			op->ams = v & 3;
			break;
		}
		break;
	case 0x40: {
		uint32_t oldDt1 = op->dt1Index, oldMul = op->mul;
		op->dt1Index = (v & 0x70) << 1;
		op->mul = v & 0x0f ? (v & 0x0f) << 1 : 1;
		if (oldDt1 != op->dt1Index) {
			op->dt1 = dt1Freq[op->dt1Index + (op->kc >> 2)];
		}
		if (oldDt1 != op->dt1Index || oldMul != op->mul) {
			op->freq = opFreq(op, op->kcIndex);
		}
		break;
	}
	case 0x60:
		op->tl = (v & 0x7f) << (ENV_BITS - 7);
		break;
	case 0x80: {
		uint32_t oldKs = op->ks, oldAr = op->ar;
		op->ks = 5 - (v >> 6);
		op->ar = v & 0x1f ? 32 + ((v & 0x1f) << 1) : 0;
		if (op->ar != oldAr || op->ks != oldKs) {
			if (op->ar + (op->kc >> op->ks) < 32 + 62) {
				op->egShAr = egRateShift[op->ar + (op->kc >> op->ks)];
				op->egSelAr = egRateSelect[op->ar + (op->kc >> op->ks)];
			} else {
				op->egShAr = 0;
				op->egSelAr = 17 * RATE_STEPS;
			}
		}
		if (op->ks != oldKs) {
			op->egShD1r = egRateShift[op->d1r + (op->kc >> op->ks)];
			op->egSelD1r = egRateSelect[op->d1r + (op->kc >> op->ks)];
			op->egShD2r = egRateShift[op->d2r + (op->kc >> op->ks)];
			op->egSelD2r = egRateSelect[op->d2r + (op->kc >> op->ks)];
			op->egShRr = egRateShift[op->rr + (op->kc >> op->ks)];
			op->egSelRr = egRateSelect[op->rr + (op->kc >> op->ks)];
		}
		break;
	}
	case 0xa0:
		op->amMask = v & 0x80 ? ~0u : 0;
		op->d1r = v & 0x1f ? 32 + ((v & 0x1f) << 1) : 0;
		op->egShD1r = egRateShift[op->d1r + (op->kc >> op->ks)];
		op->egSelD1r = egRateSelect[op->d1r + (op->kc >> op->ks)];
		break;
	case 0xc0: {
		uint32_t oldDt2 = op->dt2;
		op->dt2 = dt2Tab[v >> 6];
		if (op->dt2 != oldDt2) {
			op->freq = opFreq(op, op->kcIndex);
		}
		op->d2r = v & 0x1f ? 32 + ((v & 0x1f) << 1) : 0;
		op->egShD2r = egRateShift[op->d2r + (op->kc >> op->ks)];
		op->egSelD2r = egRateSelect[op->d2r + (op->kc >> op->ks)];
		break;
	}
	case 0xe0:
		op->d1l = d1lTab[v >> 4];
		op->rr = 34 + ((v & 0x0f) << 2);
		op->egShRr = egRateShift[op->rr + (op->kc >> op->ks)];
		op->egSelRr = egRateSelect[op->rr + (op->kc >> op->ks)];
		break;
	}
}

void ym2151Reset(struct Ym2151* y) {
	makeTables();
	memset(y, 0, sizeof(*y));
	for (int i = 0; i < 32; i++) {
		y->op[i].volume = MAX_ATT_INDEX;
		y->op[i].kcIndex = 768;
	}
	y->noiseF = noiseTab[0];
	writeReg(y, 0x1b, 0);
	writeReg(y, 0x18, 0);
	for (int i = 0x20; i < 0x100; i++) {
		writeReg(y, i, 0);
	}
}

void ym2151Write(struct Ym2151* y, int a0, uint8_t value) {
	if (a0 & 1) {
		writeReg(y, y->lastReg, value);
	} else {
		y->lastReg = value;
	}
}

uint8_t ym2151Read(const struct Ym2151* y, int a0) {
	return a0 & 1 ? (uint8_t) y->status : 0xff;
}

static int opCalc(const struct Ym2151Operator* op, unsigned env, int pm) {
	uint32_t p = (env << 3) + sinTab[(((int) ((op->phase & ~FREQ_MASK) + ((uint32_t) pm << 15))) >> FREQ_SH) & SIN_MASK];
	return p >= TL_TAB_LEN ? 0 : tlTab[p];
}

static int opCalc1(const struct Ym2151Operator* op, unsigned env, int pm) {
	int32_t i = (int32_t) ((op->phase & ~FREQ_MASK) + (uint32_t) pm);
	uint32_t p = (env << 3) + sinTab[(i >> FREQ_SH) & SIN_MASK];
	return p >= TL_TAB_LEN ? 0 : tlTab[p];
}

#define VOLUME(op) ((op)->tl + (uint32_t) (op)->volume + (am & (op)->amMask))

static void channel(struct Ym2151* y, unsigned ch, int* slot) {
	struct Ym2151Operator* op = &y->op[ch * 4];
	unsigned env;
	uint32_t am = 0;
	slot[TO_M2] = slot[TO_C1] = slot[TO_C2] = slot[TO_MEM] = 0;
	slot[op->memConnect] = op->memValue;
	if (op->ams) {
		am = y->lfa << (op->ams - 1);
	}
	env = VOLUME(op);
	{
		int32_t out = op->fbOutPrev + op->fbOutCurr;
		op->fbOutPrev = op->fbOutCurr;
		if (op->connect == TO_SPLIT) {
			slot[TO_MEM] = slot[TO_C1] = slot[TO_C2] = op->fbOutPrev;
		} else {
			slot[op->connect] = op->fbOutPrev;
		}
		op->fbOutCurr = 0;
		if (env < ENV_QUIET) {
			if (!op->fbShift) {
				out = 0;
			}
			op->fbOutCurr = opCalc1(op, env, (int) ((uint32_t) out << op->fbShift));
		}
	}
	env = VOLUME(op + 1);
	if (env < ENV_QUIET) {
		slot[op[1].connect] += opCalc(op + 1, env, slot[TO_M2]);
	}
	env = VOLUME(op + 2);
	if (env < ENV_QUIET) {
		slot[op[2].connect] += opCalc(op + 2, env, slot[TO_C1]);
	}
	env = VOLUME(op + 3);
	if (ch == 7 && (y->noise & 0x80)) {
		uint32_t noiseOut = 0;
		if (env < 0x3ff) {
			noiseOut = (env ^ 0x3ff) * 2;
		}
		slot[TO_CHANNEL + 7] += (int) (y->noiseRng & 0x10000 ? noiseOut : -noiseOut);
	} else if (env < ENV_QUIET) {
		slot[TO_CHANNEL + ch] += opCalc(op + 3, env, slot[TO_C2]);
	}
	op->memValue = slot[TO_MEM];
}

static void advanceEg(struct Ym2151* y) {
	y->egTimer += 1 << EG_SH;
	while (y->egTimer >= 3u << EG_SH) {
		y->egTimer -= 3u << EG_SH;
		y->egCnt++;
		for (int i = 0; i < 32; i++) {
			struct Ym2151Operator* op = &y->op[i];
			switch (op->state) {
			case EG_ATT:
				if (!(y->egCnt & ((1u << op->egShAr) - 1))) {
					op->volume += (~op->volume * (egInc[op->egSelAr + ((y->egCnt >> op->egShAr) & 7)])) >> 4;
					if (op->volume <= MIN_ATT_INDEX) {
						op->volume = MIN_ATT_INDEX;
						op->state = EG_DEC;
					}
				}
				break;
			case EG_DEC:
				if (!(y->egCnt & ((1u << op->egShD1r) - 1))) {
					op->volume += egInc[op->egSelD1r + ((y->egCnt >> op->egShD1r) & 7)];
					if ((uint32_t) op->volume >= op->d1l) {
						op->state = EG_SUS;
					}
				}
				break;
			case EG_SUS:
				if (!(y->egCnt & ((1u << op->egShD2r) - 1))) {
					op->volume += egInc[op->egSelD2r + ((y->egCnt >> op->egShD2r) & 7)];
					if (op->volume >= MAX_ATT_INDEX) {
						op->volume = MAX_ATT_INDEX;
						op->state = EG_OFF;
					}
				}
				break;
			case EG_REL:
				if (!(y->egCnt & ((1u << op->egShRr) - 1))) {
					op->volume += egInc[op->egSelRr + ((y->egCnt >> op->egShRr) & 7)];
					if (op->volume >= MAX_ATT_INDEX) {
						op->volume = MAX_ATT_INDEX;
						op->state = EG_OFF;
					}
				}
				break;
			}
		}
	}
}

static void advance(struct Ym2151* y) {
	unsigned i;
	int a, p;
	if (y->test & 2) {
		y->lfoPhase = 0;
	} else {
		y->lfoTimer += 1 << LFO_SH;
		if (y->lfoTimer >= y->lfoOverflow) {
			y->lfoTimer -= y->lfoOverflow;
			y->lfoCounter += y->lfoCounterAdd;
			y->lfoPhase += y->lfoCounter >> 4;
			y->lfoPhase &= 255;
			y->lfoCounter &= 15;
		}
	}
	i = y->lfoPhase;
	switch (y->lfoWsel) {
	case 0:
		a = 255 - (int) i;
		p = i < 128 ? (int) i : (int) i - 255;
		break;
	case 1:
		a = i < 128 ? 255 : 0;
		p = i < 128 ? 128 : -128;
		break;
	case 2:
		a = i < 128 ? 255 - (int) (i * 2) : (int) (i * 2) - 256;
		if (i < 64) {
			p = (int) i * 2;
		} else if (i < 128) {
			p = 255 - (int) i * 2;
		} else if (i < 192) {
			p = 256 - (int) i * 2;
		} else {
			p = (int) i * 2 - 511;
		}
		break;
	default:
		a = lfoNoiseWaveform[i];
		p = a - 128;
		break;
	}
	y->lfa = (uint32_t) (a * y->amd / 128);
	y->lfp = p * y->pmd / 128;

	y->noiseP += y->noiseF;
	i = y->noiseP >> 16;
	y->noiseP &= 0xffff;
	while (i) {
		uint32_t j = ((y->noiseRng ^ (y->noiseRng >> 3)) & 1) ^ 1;
		y->noiseRng = (j << 16) | (y->noiseRng >> 1);
		i--;
	}

	for (int ch = 0; ch < 8; ch++) {
		struct Ym2151Operator* op = &y->op[ch * 4];
		int32_t mod = 0;
		if (op->pms) {
			mod = y->lfp;
			if (op->pms < 6) {
				mod >>= 6 - op->pms;
			} else {
				mod *= 1 << (op->pms - 5);
			}
		}
		if (mod) {
			uint32_t kcChannel = op->kcIndex + (uint32_t) mod;
			for (int k = 0; k < 4; k++) {
				op[k].phase += opFreq(&op[k], kcChannel);
			}
		} else {
			for (int k = 0; k < 4; k++) {
				op[k].phase += op[k].freq;
			}
		}
	}

	// CSM keys every operator on and then off, after the phase generator (as the chip does)
	if (y->csmReq) {
		if (y->csmReq == 2) {
			for (int k = 0; k < 32; k++) {
				keyOn(&y->op[k], 2, y->egCnt);
			}
			y->csmReq = 1;
		} else {
			for (int k = 0; k < 32; k++) {
				keyOff(&y->op[k], 2);
			}
			y->csmReq = 0;
		}
	}
}

// The timers' overflows in the next clocks of the chip
static void timers(struct Ym2151* y, uint32_t clocks) {
	if (y->timerALeft) {
		while (clocks >= y->timerALeft) {
			clocks -= y->timerALeft;
			y->timerALeft = 64 * (1024 - y->timerAIndex);
			if (y->irqEnable & 0x80) {
				y->csmReq = 2;
			}
			if (y->irqEnable & 0x04) {
				y->status |= 1;
			}
		}
		y->timerALeft -= clocks;
	}
}

static void timerB(struct Ym2151* y, uint32_t clocks) {
	if (y->timerBLeft) {
		while (clocks >= y->timerBLeft) {
			clocks -= y->timerBLeft;
			y->timerBLeft = 1024 * (256 - y->timerBIndex);
			if (y->irqEnable & 0x08) {
				y->status |= 2;
			}
		}
		y->timerBLeft -= clocks;
	}
}

bool ym2151Run(struct Ym2151* y, uint32_t* clocks, int* sample) {
	uint32_t step = 64u - y->sub;
	if (*clocks < step) {
		timers(y, *clocks);
		timerB(y, *clocks);
		y->sub += (uint8_t) *clocks;
		*clocks = 0;
		return false;
	}
	*clocks -= step;
	y->sub = 0;
	advanceEg(y);
	int slot[TO_SLOTS] = { 0 };
	for (unsigned ch = 0; ch < 8; ch++) {
		channel(y, ch, slot);
	}
	int left = 0, right = 0;
	for (int ch = 0; ch < 8; ch++) {
		left += (int) ((uint32_t) slot[TO_CHANNEL + ch] & y->pan[2 * ch]);
		right += (int) ((uint32_t) slot[TO_CHANNEL + ch] & y->pan[2 * ch + 1]);
	}
	left = left > 32767 ? 32767 : left < -32768 ? -32768 : left;
	right = right > 32767 ? 32767 : right < -32768 ? -32768 : right;
	*sample = left + right;
	advance(y);
	timers(y, step);
	timerB(y, step);
	return true;
}

void ym2151Loaded(struct Ym2151* y) {
	// Each operator's indexes into the frequency, detune and envelope tables, as the registers can
	// set them, and a level the envelope reaches
	for (int i = 0; i < 32; i++) {
		struct Ym2151Operator* op = &y->op[i];
		op->dt1Index &= 0xE0;
		if (op->dt2 != dt2Tab[1] && op->dt2 != dt2Tab[2] && op->dt2 != dt2Tab[3]) {
			op->dt2 = 0;
		}
		STATE_WITHIN(op->kcIndex, 768, 768 + 96 * 64 + 63);
		STATE_BELOW(op->kc, 128);
		STATE_WITHIN(op->ks, 2, 5);
		STATE_BELOW(op->ar, 95);
		STATE_BELOW(op->d1r, 95);
		STATE_BELOW(op->d2r, 95);
		STATE_BELOW(op->rr, 95);
		uint8_t* const shifts[] = { &op->egShAr, &op->egShD1r, &op->egShD2r, &op->egShRr };
		uint8_t* const selects[] = { &op->egSelAr, &op->egSelD1r, &op->egSelD2r, &op->egSelRr };
		for (int k = 0; k < 4; k++) {
			STATE_BELOW(*shifts[k], 32);
			STATE_BELOW(*selects[k], 18 * RATE_STEPS + 1);
		}
		STATE_WITHIN(op->volume, MIN_ATT_INDEX, MAX_ATT_INDEX);
		STATE_BELOW(op->tl, ENV_LEN);
		STATE_BELOW(op->d1l, ENV_LEN);
		STATE_BELOW(op->state, EG_ATT + 1);
		op->ams &= 3;
		op->pms &= 7;
		// The first operator of a channel may split its output; the others send it to one slot
		STATE_WITHIN(op->connect, i % 4 ? 0 : TO_SPLIT, TO_SLOTS - 1);
		STATE_WITHIN(op->memConnect, 0, TO_SLOTS - 1);
		STATE_BELOW(op->fbShift, 14);
		STATE_WITHIN(op->fbOutCurr, -(1 << 20), 1 << 20);
		STATE_WITHIN(op->fbOutPrev, -(1 << 20), 1 << 20);
		STATE_WITHIN(op->memValue, -(1 << 20), 1 << 20);
	}
	y->lfoPhase &= 255;
	y->lfoCounter &= 15;
	y->lfoWsel &= 3;
	y->amd &= 0x7F;
	STATE_WITHIN(y->pmd, 0, 127);
	y->noiseP &= 0xFFFF;
	STATE_BELOW(y->noiseF, 65537);
	for (int i = 0; i < 8; i++) {
		y->connect[i] &= 7;
	}
	y->timerAIndex &= 0x3FF;
	y->timerBIndex &= 0xFF;
	STATE_BELOW(y->sub, 64);
}
