// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The spawned mobys a member sees as the host's game makes them (world.hpp): what an enemy fires and
// what flies off a moby that breaks or dies. Each runs in the host's game only, where the enemies,
// rocks and machines that make them run, so a member saw an enemy shoot nothing and a dead one go
// with no debris. They go as the host's creatures do (SPAWN, then driven from WORLD).
//
// From the SDK's catalogue (catalogue/rac1/behaviour.tsv, the class numbers both discs share):
//   shots: the enemies' own projectiles, by their update (ProjectileUpdate, HomingProjectileUpdate,
//     HovenShotUpdate, GuidedRocketUpdate, EnemyShotUpdate, FireballUpdate, LobbedBombUpdate and
//     the like), and 722, Novalis' birdbot's shot (the catalogue's FallingDropUpdate; the class
//     spawn_birdbot_projectile makes). Not the hero's own (bomb, mines, missiles, Devastator).
//   debris: every class whose update is FxGroupUpdate (the parts SpawnBreakFragment throws off a
//     dying enemy), DebrisMobyUpdate, FallingDebrisUpdate, SpinningDebrisUpdate,
//     HeavyTumblingDebrisUpdate, TumblingDebrisUpdate, ShardDebrisUpdate, GravityDebrisUpdate,
//     FlyingBurstUpdate or FallingChunkUpdate. Not DebrisBounceUpdate: a crate's fragments, which
//     each game makes as its own crate breaks.

#ifndef MULTIPLAYER_EFFECTS_HPP
#define MULTIPLAYER_EFFECTS_HPP

#include <algorithm>
#include <iterator>

namespace mp {

// An enemy's shot (sorted).
inline constexpr int kShotClasses[] = {
    49, 50, 82, 184, 248, 281, 295, 409, 435, 624, 722, 833, 983, 1017, 1049, 1110, 1238, 1258,
    1475,
};

// Debris (sorted).
inline constexpr int kDebrisClasses[] = {
    200, 201, 205, 206, 207, 210, 313, 320, 321, 441, 442, 443, 445, 448, 449, 450, 451, 464, 465,
    686, 696, 697, 698, 787, 882, 1085, 1086, 1087, 1088, 1089, 1208, 1505, 1506, 1517, 1518, 1522,
    1525, 1526, 1528, 1529, 1533, 1534, 1537, 1538, 1539, 1569, 1570, 1571, 1572, 1588, 1589, 1590,
    1591, 1592, 1593, 1594, 1595, 1599, 1601, 1602, 1603, 1604, 1605, 1606, 1607, 1608, 1609, 1610,
    1611, 1612, 1613, 1614, 1615, 1616, 1617, 1618, 1619, 1620, 1621, 1622, 1623, 1624, 1652, 1653,
    1654, 1656, 1657, 1658, 1659, 1661, 1662, 1665, 1666, 1673, 1674, 1675, 1676, 1678, 1679, 1680,
    1688, 1689, 1690, 1692, 1693, 1694, 1695, 1696, 1697, 1698, 1699, 1700, 1701, 1702, 1703, 1704,
    1705, 1706, 1707, 1708, 1709, 1710, 1711, 1712, 1713, 1714, 1715, 1716, 1717, 1718, 1719, 1720,
    1721, 1722, 1724, 1726, 1727, 1728, 1729, 1730, 1731, 1732, 1733, 1734, 1735, 1736, 1737, 1738,
    1739, 1740, 1741, 1742, 1743, 1744, 1745, 1746, 1747, 1748, 1749, 1751, 1752, 1753, 1754, 1755,
    1756, 1757, 1759, 1760, 1761, 1762, 1763, 1764, 1765, 1769, 1770, 1786, 1787, 1790, 1791, 1792,
    1793, 1794, 1796, 1801, 1802, 1803, 1804, 1806, 1807, 1814, 1815, 1817, 1821, 1829, 1830, 1831,
    1832, 1833, 1836, 1838, 1846, 1847, 1851, 1858, 1861, 1864, 1867, 1868, 1869, 1870, 1875, 1878,
    1909, 1914, 1915, 1916, 1917, 1922, 1924, 1925, 1926, 1927, 1933, 1934, 1935, 1936, 1939, 1940,
    1941, 1942, 1944, 1945, 1946, 1961, 1962, 1963,
};

// Returns whether `oclass` is an enemy's shot.
inline bool enemy_shot_class(int oclass) {
    return std::binary_search(std::begin(kShotClasses), std::end(kShotClasses), oclass);
}

// Returns whether `oclass` is debris a breaking or dying moby throws off.
inline bool debris_class(int oclass) {
    return std::binary_search(std::begin(kDebrisClasses), std::end(kDebrisClasses), oclass);
}

// Returns whether a member sees `oclass` as the host's game spawns it (a shot or debris).
inline bool effect_class(int oclass) {
    return enemy_shot_class(oclass) || debris_class(oclass);
}

}  // namespace mp

#endif  // MULTIPLAYER_EFFECTS_HPP
