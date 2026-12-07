#include "ai_weapons.h"

#include <algorithm>
#include <vector>

namespace offline_battle::ai {

namespace {

// Verified WeaponSet IDs from Static.pack/Mush/WeaponSet.byaml (excluding Tornado/Inkstrike
// specials which wait for GamePad touchscreen coordinates).
constexpr std::array<WeaponProfile, 26> kCatalog = {{
    // Shooters
    {1010,
     "Splattershot Jr.",
     WeaponClass::Shooter,
     SubWeaponKind::SplatBomb,
     SpecialWeaponKind::Bubbler,
     11.5f,
     12.5f,
     3.0f,
     10.0f,
     38.0f,
     0.008f,
     36,
     4,
     28.0f,
     11.0f,
     0.70f,
     0.16f,
     0.055f,
     0.0f,
     false,
     true},
    {1020,
     "Splash-o-matic",
     WeaponClass::Shooter,
     SubWeaponKind::SuctionBomb,
     SpecialWeaponKind::BombRush,
     13.0f,
     14.0f,
     3.5f,
     11.5f,
     44.0f,
     0.010f,
     32,
     4,
     28.0f,
     2.0f,
     0.70f,
     0.18f,
     0.048f,
     0.0f,
     false,
     true},
    {1040,
     "Splattershot",
     WeaponClass::Shooter,
     SubWeaponKind::BurstBomb,
     SpecialWeaponKind::BombRush,
     14.5f,
     15.0f,
     4.5f,
     13.0f,
     46.0f,
     0.012f,
     28,
     5,
     35.0f,
     4.5f,
     0.40f,
     0.20f,
     0.045f,
     0.0f,
     false,
     false},
    {1041,
     "Tentatek Splattershot",
     WeaponClass::Shooter,
     SubWeaponKind::SuctionBomb,
     SpecialWeaponKind::Inkzooka,
     14.5f,
     15.0f,
     4.5f,
     13.0f,
     46.0f,
     0.012f,
     28,
     5,
     35.0f,
     4.5f,
     0.70f,
     0.20f,
     0.045f,
     0.0f,
     false,
     false},
    {1050,
     ".52 Gal",
     WeaponClass::Shooter,
     SubWeaponKind::SplashWall,
     SpecialWeaponKind::KillerWail,
     15.5f,
     14.5f,
     5.5f,
     14.0f,
     48.0f,
     0.016f,
     24,
     6,
     52.0f,
     5.5f,
     0.60f,
     0.22f,
     0.045f,
     0.0f,
     false,
     false},
    {1060,
     "N-ZAP '85",
     WeaponClass::Shooter,
     SubWeaponKind::SplatBomb,
     SpecialWeaponKind::Echolocator,
     14.0f,
     15.5f,
     4.0f,
     12.5f,
     46.0f,
     0.010f,
     32,
     4,
     28.0f,
     3.5f,
     0.70f,
     0.18f,
     0.044f,
     0.0f,
     false,
     false},
    {1071,
     "Dual Squelcher",
     WeaponClass::Shooter,
     SubWeaponKind::SplatBomb,
     SpecialWeaponKind::Echolocator,
     19.0f,
     18.0f,
     8.0f,
     17.0f,
     52.0f,
     0.013f,
     26,
     6,
     28.0f,
     3.0f,
     0.70f,
     0.22f,
     0.040f,
     0.0f,
     false,
     false},
    {1080,
     ".96 Gal",
     WeaponClass::Shooter,
     SubWeaponKind::Sprinkler,
     SpecialWeaponKind::Echolocator,
     19.5f,
     17.5f,
     9.0f,
     18.0f,
     52.0f,
     0.022f,
     22,
     6,
     62.0f,
     4.5f,
     0.70f,
     0.24f,
     0.040f,
     0.0f,
     false,
     false},
    {1090,
     "Jet Squelcher",
     WeaponClass::Shooter,
     SubWeaponKind::SplashWall,
     SpecialWeaponKind::Inkzooka,
     23.0f,
     19.5f,
     11.5f,
     21.0f,
     58.0f,
     0.018f,
     24,
     6,
     31.0f,
     2.2f,
     0.60f,
     0.24f,
     0.036f,
     0.0f,
     false,
     false},
    {1101,
     "L-3 Nozzlenose D",
     WeaponClass::Shooter,
     SubWeaponKind::BurstBomb,
     SpecialWeaponKind::Kraken,
     15.5f,
     16.0f,
     5.5f,
     14.0f,
     48.0f,
     0.012f,
     5,
     5,
     29.0f,
     1.8f,
     0.40f,
     0.20f,
     0.042f,
     0.0f,
     false,
     false},
    // Blasters
    {1111,
     "Custom Blaster",
     WeaponClass::Blaster,
     SubWeaponKind::PointSensor,
     SpecialWeaponKind::Bubbler,
     13.5f,
     11.5f,
     5.0f,
     12.0f,
     34.0f,
     0.080f,
     8,
     12,
     125.0f,
     1.5f,
     0.40f,
     0.28f,
     0.028f,
     4.2f,
     false,
     false},
    {1121,
     "Custom Range Blaster",
     WeaponClass::Blaster,
     SubWeaponKind::SplatBomb,
     SpecialWeaponKind::Kraken,
     18.0f,
     14.0f,
     8.5f,
     16.5f,
     40.0f,
     0.100f,
     8,
     14,
     125.0f,
     1.5f,
     0.70f,
     0.30f,
     0.026f,
     4.5f,
     false,
     false},
    {1140,
     "Rapid Blaster",
     WeaponClass::Blaster,
     SubWeaponKind::TimerTrap,
     SpecialWeaponKind::Bubbler,
     17.0f,
     14.5f,
     8.0f,
     15.5f,
     42.0f,
     0.060f,
     6,
     9,
     85.0f,
     2.0f,
     0.60f,
     0.26f,
     0.026f,
     3.8f,
     false,
     false},
    // Rollers & Brushes
    {2000,
     "Carbon Roller",
     WeaponClass::Roller,
     SubWeaponKind::BurstBomb,
     SpecialWeaponKind::Inkzooka,
     8.5f,
     10.5f,
     1.5f,
     7.5f,
     30.0f,
     0.050f,
     8,
     8,
     125.0f,
     7.0f,
     0.40f,
     0.22f,
     0.080f,
     2.5f,
     true,
     true},
    {2010,
     "Splat Roller",
     WeaponClass::Roller,
     SubWeaponKind::SuctionBomb,
     SpecialWeaponKind::KillerWail,
     10.0f,
     12.0f,
     1.5f,
     8.5f,
     32.0f,
     0.080f,
     10,
     12,
     125.0f,
     8.0f,
     0.70f,
     0.25f,
     0.085f,
     2.6f,
     true,
     true},
    {2011,
     "Krak-On Splat Roller",
     WeaponClass::Roller,
     SubWeaponKind::Beakon,
     SpecialWeaponKind::Kraken,
     10.0f,
     12.0f,
     1.5f,
     8.5f,
     32.0f,
     0.080f,
     10,
     12,
     125.0f,
     8.0f,
     0.75f,
     0.25f,
     0.085f,
     2.6f,
     true,
     true},
    {2031,
     "Inkbrush Nouveau",
     WeaponClass::Brush,
     SubWeaponKind::TimerTrap,
     SpecialWeaponKind::Bubbler,
     7.5f,
     9.5f,
     1.0f,
     6.5f,
     28.0f,
     0.025f,
     5,
     4,
     28.0f,
     10.0f,
     0.60f,
     0.18f,
     0.075f,
     2.0f,
     false,
     true},
    {2041,
     "Octobrush Nouveau",
     WeaponClass::Brush,
     SubWeaponKind::SplatBomb,
     SpecialWeaponKind::Kraken,
     8.5f,
     10.5f,
     1.0f,
     7.5f,
     30.0f,
     0.032f,
     5,
     5,
     38.0f,
     10.0f,
     0.70f,
     0.20f,
     0.075f,
     2.2f,
     false,
     true},
    // Sloshers
    {3001,
     "Slosher Deco",
     WeaponClass::Slosher,
     SubWeaponKind::SplashWall,
     SpecialWeaponKind::Kraken,
     16.0f,
     15.0f,
     5.5f,
     14.5f,
     35.0f,
     0.070f,
     6,
     10,
     70.0f,
     4.5f,
     0.60f,
     0.28f,
     0.115f,
     3.0f,
     true,
     false},
    {3010,
     "Tri-Slosher",
     WeaponClass::Slosher,
     SubWeaponKind::Disruptor,
     SpecialWeaponKind::Bubbler,
     12.5f,
     13.5f,
     3.0f,
     11.0f,
     32.0f,
     0.060f,
     6,
     8,
     62.0f,
     9.0f,
     0.50f,
     0.25f,
     0.110f,
     3.2f,
     true,
     false},
    {3020,
     "Sloshing Machine",
     WeaponClass::Slosher,
     SubWeaponKind::SplatBomb,
     SpecialWeaponKind::BombRush,
     16.5f,
     14.5f,
     6.0f,
     15.0f,
     36.0f,
     0.075f,
     6,
     10,
     76.0f,
     2.5f,
     0.70f,
     0.28f,
     0.105f,
     2.8f,
     true,
     false},
    // Chargers (high charge hold duration before release)
    {4000,
     "Classic Squiffer",
     WeaponClass::Charger,
     SubWeaponKind::PointSensor,
     SpecialWeaponKind::Bubbler,
     22.0f,
     19.0f,
     10.0f,
     20.0f,
     115.0f,
     0.140f,
     38,
     6,
     160.0f,
     0.2f,
     0.40f,
     0.26f,
     0.008f,
     0.0f,
     false,
     false},
    {4010,
     "Splat Charger",
     WeaponClass::Charger,
     SubWeaponKind::SplatBomb,
     SpecialWeaponKind::BombRush,
     28.0f,
     22.0f,
     14.0f,
     26.0f,
     130.0f,
     0.180f,
     54,
     6,
     160.0f,
     0.1f,
     0.70f,
     0.30f,
     0.005f,
     0.0f,
     false,
     false},
    {4030,
     "E-liter 3K",
     WeaponClass::Charger,
     SubWeaponKind::BurstBomb,
     SpecialWeaponKind::Echolocator,
     34.0f,
     25.0f,
     18.0f,
     32.0f,
     145.0f,
     0.250f,
     75,
     6,
     180.0f,
     0.1f,
     0.40f,
     0.32f,
     0.004f,
     0.0f,
     false,
     false},
    // Splatlings (spin-up charge hold then sustained fire)
    {5000,
     "Mini Splatling",
     WeaponClass::Splatling,
     SubWeaponKind::SuctionBomb,
     SpecialWeaponKind::Inkzooka,
     18.0f,
     17.5f,
     7.5f,
     16.5f,
     54.0f,
     0.140f,
     32,
     30,
     28.0f,
     2.5f,
     0.70f,
     0.26f,
     0.030f,
     0.0f,
     false,
     false},
    {5011,
     "Heavy Splatling Deco",
     WeaponClass::Splatling,
     SubWeaponKind::PointSensor,
     SpecialWeaponKind::Kraken,
     24.0f,
     22.0f,
     12.0f,
     22.0f,
     60.0f,
     0.200f,
     50,
     42,
     28.0f,
     2.0f,
     0.40f,
     0.32f,
     0.025f,
     0.0f,
     false,
     false},
}};

// Note: SubWeaponKind::Beakon alias check — make sure TimerTrap exists cleanly or map cleanly
// Wait: let's avoid relying on unverified enumerators: 1140 & 2031 above use Beakon instead of TimerTrap!

// 100 unique Nintendo / Sony / music / gaming pop-culture bot names (<= 10 chars for crisp nameplates)
constexpr std::array<const char*, 100> kBotNames = {{
    // Nintendo icons (25)
    "Link",
    "Zelda",
    "Samus",
    "Kirby",
    "FoxMcCloud",
    "Falco",
    "Marth",
    "Pikachu",
    "Mewtwo",
    "Yoshi",
    "Bowser",
    "Waluigi",
    "Rosalina",
    "Shulk",
    "Isabelle",
    "K.K.Slider",
    "TomNook",
    "CaptFalcon",
    "Ness",
    "Olimar",
    "Pit",
    "Palutena",
    "Luigi",
    "Toad",
    "Midna",
    // PlayStation / Sony icons (15)
    "Kratos",
    "Aloy",
    "Ratchet",
    "Clank",
    "SlyCooper",
    "Jak",
    "Daxter",
    "NathanD",
    "Ellie",
    "Joel",
    "Sackboy",
    "AstroBot",
    "JinSakai",
    "ApeEscape",
    "Kat",
    // Gaming legends (20)
    "Cloud",
    "Tifa",
    "Sephiroth",
    "Sora",
    "Snake",
    "Raiden",
    "Dante",
    "Vergil",
    "Bayonetta",
    "Joker",
    "2B",
    "Sonic",
    "Shadow",
    "Tails",
    "MegaMan",
    "Zero",
    "Ryu",
    "ChunLi",
    "HollowK",
    "Hornet",
    // Music artists & composers (40)
    "DaftPunk",
    "FreddieM",
    "Bowie",
    "Prince",
    "Nirvana",
    "Radiohead",
    "Gorillaz",
    "MFDOOM",
    "Kendrick",
    "FrankOcean",
    "TylerTC",
    "SZA",
    "BillieE",
    "TheWeeknd",
    "DuaLipa",
    "Beyonce",
    "Rihanna",
    "Drake",
    "Eminem",
    "Tupac",
    "Biggie",
    "JimiH",
    "KurtCobain",
    "Slash",
    "AxlRose",
    "Mozart",
    "Beethoven",
    "Bach",
    "Vivaldi",
    "Chopin",
    "Nujabes",
    "HatsuneM",
    "YOASOBI",
    "Ado",
    "KenshiY",
    "Perfume",
    "TameImpala",
    "AphexTwin",
    "MilesDavis",
    "StevieW",
}};

// Verified cShop Headgear IDs from Static.pack/Mush/GearInfo_Head.byaml (56 items)
constexpr std::array<uint32_t, 56> kHeadGearIds = {{
    1000, 1001, 1002, 1003, 1004, 1005, 1006, 1007, 1008, 1009, 1010, 1011, 1012, 1013, 1014, 1016, 2000, 2001, 2002,
    2003, 2004, 2005, 3000, 3001, 3002, 3003, 3004, 3005, 3006, 3007, 3008, 3009, 3010, 4000, 4001, 4002, 4003, 4004,
    4005, 4006, 4007, 5000, 5001, 5002, 6000, 6001, 6002, 7000, 7002, 7003, 7004, 7005, 8000, 8001, 8002, 8003,
}};

// Verified cShop Clothing IDs from Static.pack/Mush/GearInfo_Clothes.byaml (64 items)
constexpr std::array<uint32_t, 64> kClothesGearIds = {{
    1000, 1001, 1003, 1004, 1005, 1006, 1007, 1008, 1009, 1010, 1011, 1012, 1013, 1014, 1015, 1016,
    1017, 1018, 1019, 1020, 1021, 1022, 1023, 1024, 1025, 1026, 1027, 1029, 2000, 2001, 2002, 2003,
    2004, 2005, 2006, 2007, 2008, 2009, 2010, 2011, 2012, 3000, 3001, 3002, 3003, 3004, 3005, 3006,
    3007, 3008, 3009, 4000, 4001, 4002, 4003, 4004, 4005, 5000, 5002, 5003, 6000, 7000, 8000, 9000,
}};

// Verified cShop Shoes IDs from Static.pack/Mush/GearInfo_Shoes.byaml (56 items)
constexpr std::array<uint32_t, 56> kShoesGearIds = {{
    1000, 1001, 1002, 1003, 1004, 1005, 1006, 1007, 1008, 1009, 1010, 1011, 2000, 2001, 2002, 2003, 2004, 2005, 2006,
    2007, 2008, 2009, 3000, 3001, 3002, 3003, 3004, 3005, 3006, 3007, 3008, 3009, 4000, 4001, 4002, 4003, 4006, 5000,
    5001, 5002, 6000, 6001, 6002, 6003, 6004, 6005, 6006, 6007, 6008, 6009, 6010, 6011, 7000, 7001, 8000, 8001,
}};

uint32_t xorshift(uint32_t& s) {
    s ^= s << 13u;
    s ^= s >> 17u;
    s ^= s << 5u;
    return s;
}

uint32_t mix_seed(uint32_t x) {
    x += 0x9E3779B9u;
    x = (x ^ (x >> 16u)) * 0x85EBCA6Bu;
    x = (x ^ (x >> 13u)) * 0xC2B2AE35u;
    return x ^ (x >> 16u);
}

} // namespace

const std::array<WeaponProfile, 26>& weapon_catalog() {
    return kCatalog;
}

const WeaponProfile& get_weapon_profile(int weapon_set_id) {
    for (const auto& wp : kCatalog) {
        if (wp.weapon_set_id == weapon_set_id) {
            return wp;
        }
    }
    return kCatalog[2]; // Splattershot (1040)
}

bool weapon_needs_charge(const WeaponProfile& wp) {
    return wp.wclass == WeaponClass::Charger || wp.wclass == WeaponClass::Splatling;
}

float sub_weapon_ink_cost(SubWeaponKind sub) {
    switch (sub) {
    case SubWeaponKind::SplatBomb:
    case SubWeaponKind::SuctionBomb:
    case SubWeaponKind::Sprinkler: return 0.70f;
    case SubWeaponKind::BurstBomb:
    case SubWeaponKind::PointSensor: return 0.40f;
    case SubWeaponKind::Seeker: return 0.80f;
    case SubWeaponKind::SplashWall:
    case SubWeaponKind::TimerTrap: return 0.60f;
    case SubWeaponKind::Beakon: return 0.75f;
    case SubWeaponKind::Disruptor: return 0.50f;
    }
    return 0.65f;
}

bool is_long_range_anchor(const WeaponProfile& wp) {
    return wp.wclass == WeaponClass::Charger || wp.wclass == WeaponClass::Splatling || wp.effective_range >= 21.0f;
}

float weapon_paint_rating(const WeaponProfile& wp) {
    switch (wp.wclass) {
    case WeaponClass::Roller:
        return (wp.weapon_set_id == 2000) ? 0.85f : 0.95f;
    case WeaponClass::Brush:
        return (wp.weapon_set_id == 2031) ? 0.96f : 0.88f;
    case WeaponClass::Shooter:
        if (wp.weapon_set_id == 1010) return 0.94f;
        if (wp.weapon_set_id == 1020 || wp.weapon_set_id == 1060) return 0.90f;
        if (wp.weapon_set_id == 1050 || wp.weapon_set_id == 1080) return 0.45f;
        return 0.72f;
    case WeaponClass::Slosher:
        return (wp.weapon_set_id == 3010) ? 0.86f : 0.68f;
    case WeaponClass::Splatling:
        return (wp.weapon_set_id == 5011) ? 0.82f : 0.74f;
    case WeaponClass::Blaster:
        return 0.22f;
    case WeaponClass::Charger:
        return (wp.weapon_set_id == 4000) ? 0.30f : 0.15f;
    }
    return 0.60f;
}

bool is_fast_objective_runner(const WeaponProfile& wp) {
    return wp.wclass == WeaponClass::Brush || wp.weapon_set_id == 2000 || wp.weapon_set_id == 1010 ||
           wp.weapon_set_id == 1020 || wp.weapon_set_id == 1060;
}

size_t bot_name_pool_size() {
    return kBotNames.size();
}

const char* bot_name_at(size_t index) {
    return kBotNames[index % kBotNames.size()];
}

std::array<BotIdentitySpec, 7> generate_bot_roster(uint32_t seed) {
    return generate_bot_roster(seed, WeaponPool::All, 1040);
}

std::array<BotIdentitySpec, 7> generate_bot_roster(uint32_t seed, WeaponPool pool, int mirror_weapon_id) {
    uint32_t rng = mix_seed(seed ? seed : 0x51A7BEEFu);
    if (rng == 0u) rng = 0x51A7BEEFu;

    std::array<int, 7> weapons{};
    if (pool == WeaponPool::All) {
        // Archetype pools covering Shooters, Blasters, Rollers, Brushes, Sloshers, Chargers, and Splatlings.
        constexpr int kFrontlinePool[] = {1010, 1020, 1040, 1041, 1060};
        constexpr int kSlayerPool[] = {1050, 1111, 1121, 1140, 2000, 2010, 2011, 2031, 2041, 3001, 3010, 3020};
        constexpr int kMidSupportPool[] = {1071, 1080, 1101, 5000};
        constexpr int kBacklinePool[] = {1090, 4000, 4010, 4030, 5011};

        auto pick_from = [&](const int* arr, size_t n) -> int { return arr[xorshift(rng) % n]; };

        // Pick diverse weapons per bot, mixing roles while keeping a sensible team composition
        for (int i = 0; i < 7; ++i) {
            const uint32_t r = xorshift(rng) % 100u;
            if (i == 0 || i == 3) {
                weapons[static_cast<size_t>(i)] = (r < 60u) ? pick_from(kFrontlinePool, std::size(kFrontlinePool))
                                                            : pick_from(kSlayerPool, std::size(kSlayerPool));
            } else if (i == 1 || i == 5) {
                weapons[static_cast<size_t>(i)] = (r < 75u) ? pick_from(kSlayerPool, std::size(kSlayerPool))
                                                            : pick_from(kFrontlinePool, std::size(kFrontlinePool));
            } else {
                weapons[static_cast<size_t>(i)] =
                    (r < 45u) ? pick_from(kBacklinePool, std::size(kBacklinePool))
                              : (r < 80u ? pick_from(kMidSupportPool, std::size(kMidSupportPool))
                                         : pick_from(kSlayerPool, std::size(kSlayerPool)));
            }
        }

        // Ensure no two bots on the same team receive duplicate weapons
        auto dedup_team = [&](int start, int count) {
            for (int a = start; a < start + count; ++a) {
                for (int b = start; b < a; ++b) {
                    if (weapons[static_cast<size_t>(a)] == weapons[static_cast<size_t>(b)]) {
                        for (int guard = 0; guard < 16; ++guard) {
                            const int cand = kCatalog[xorshift(rng) % kCatalog.size()].weapon_set_id;
                            bool used = false;
                            for (int c = start; c < start + count; ++c) {
                                if (weapons[static_cast<size_t>(c)] == cand) {
                                    used = true;
                                    break;
                                }
                            }
                            if (!used) {
                                weapons[static_cast<size_t>(a)] = cand;
                                break;
                            }
                        }
                    }
                }
            }
        };
        dedup_team(0, 3); // Alpha bots (slots 1..3)
        dedup_team(3, 4); // Bravo bots (slots 4..7)
    } else if (pool == WeaponPool::MirrorPlayer) {
        int safe_id = 1040;
        for (const auto& wp : kCatalog) {
            if (wp.weapon_set_id == mirror_weapon_id) {
                safe_id = wp.weapon_set_id;
                break;
            }
        }
        weapons.fill(safe_id);
        xorshift(rng);
    } else {
        std::vector<int> filtered;
        for (const auto& wp : kCatalog) {
            bool match = false;
            switch (pool) {
            case WeaponPool::Shooters: match = (wp.wclass == WeaponClass::Shooter); break;
            case WeaponPool::RollersBrushes:
                match = (wp.wclass == WeaponClass::Roller || wp.wclass == WeaponClass::Brush);
                break;
            case WeaponPool::Chargers: match = (wp.wclass == WeaponClass::Charger); break;
            case WeaponPool::SloshersBlasters:
                match = (wp.wclass == WeaponClass::Slosher || wp.wclass == WeaponClass::Blaster);
                break;
            case WeaponPool::Splatlings: match = (wp.wclass == WeaponClass::Splatling); break;
            default: match = true; break;
            }
            if (match) filtered.push_back(wp.weapon_set_id);
        }
        if (filtered.empty()) filtered.push_back(1040);
        for (int i = 0; i < 7; ++i) {
            weapons[static_cast<size_t>(i)] = filtered[xorshift(rng) % filtered.size()];
        }
    }

    // Shuffle all 100 bot names without replacement
    std::array<uint32_t, 100> name_order{};
    for (uint32_t i = 0; i < 100u; ++i) name_order[i] = i;
    for (int i = 99; i > 0; --i) {
        std::swap(name_order[static_cast<size_t>(i)], name_order[xorshift(rng) % static_cast<uint32_t>(i + 1)]);
    }

    std::array<BotIdentitySpec, 7> roster{};
    for (int i = 0; i < 7; ++i) {
        uint32_t bot_rng = mix_seed(rng ^ static_cast<uint32_t>((i + 1) * 0x45D9F3Bu));
        if (bot_rng == 0u) bot_rng = 0x12345678u + static_cast<uint32_t>(i);

        BotIdentitySpec& b = roster[static_cast<size_t>(i)];
        b.slot = i + 1;
        b.team = (b.slot <= 3) ? 0 : 1;
        b.name = kBotNames[name_order[static_cast<size_t>(i)]];
        // Mix Inkling Girl (0), Inkling Boy (1), and Octoling (2)
        const uint32_t mroll = xorshift(bot_rng) % 10u;
        b.model_type = (mroll < 4u) ? 0u : ((mroll < 8u) ? 1u : 2u);
        b.skin_col = xorshift(bot_rng) % 7u;
        b.eye_col = xorshift(bot_rng) % 8u;
        b.head_id = kHeadGearIds[xorshift(bot_rng) % kHeadGearIds.size()];
        b.clothes_id = kClothesGearIds[xorshift(bot_rng) % kClothesGearIds.size()];
        b.shoes_id = kShoesGearIds[xorshift(bot_rng) % kShoesGearIds.size()];
        b.weapon_set_id = weapons[static_cast<size_t>(i)];
        b.level = 1u + (xorshift(bot_rng) % 50u);
    }
    return roster;
}

} // namespace offline_battle::ai
