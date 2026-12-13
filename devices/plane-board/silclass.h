// Plane board: which 130 px picture and which radar mark a plane gets (owner decision 13 Dec 2026).
//
// One function decides both (pb_pic), so the big picture and the radar mark can never disagree.
// - Type in the type table (typeclass.h, pb_type_kind): the table says what broad kind the plane is (jet, propeller,
//   rotor, balloon). The hand lists below may refine the picture (A320 keeps its own, a King Air its twin), but only
//   when they agree on the broad kind: a prefix like "A33" must not turn a small single prop into a wide-body.
// - Type not in the table, or no type: the hand lists as before (their prefixes catch codes the table may lack),
//   then the emitter category the plane sends, then no picture at all. With nothing known an airliner would be a guess.
// Pure functions only, so the rule is tested on a computer.
#pragma once
#include <string>
#include "typeclass.h"

// The pictures, in the order of the images in common.yaml (pick_silhouette). 0 to 11 are also the hand lists' classes,
// so a hand class is its own picture.
enum PbPic {
  PB_PIC_NONE = -1,
  PB_PIC_A320 = 0,
  PB_PIC_B738,
  PB_PIC_A380,
  PB_PIC_HEAVY_4E,
  PB_PIC_HEAVY_2E,
  PB_PIC_AIRLINER,
  PB_PIC_JET_SWEPT,
  PB_PIC_JET_NONSWEPT,
  PB_PIC_TWIN_LARGE,
  PB_PIC_TWIN_SMALL,
  PB_PIC_HELICOPTER,
  PB_PIC_CESSNA,
  PB_PIC_GLIDER,
  PB_PIC_BALLOON,
};

// Radar marks (layout spec 12.2), the low bits of the kind in radar_pts: 0 the jet triangle, 1 the propeller cross,
// 2 the helicopter mark
enum PbMark { PB_MARK_JET = 0, PB_MARK_PROP = 1, PB_MARK_HELI = 2 };

// Which hand-made list a type code is in (layout spec 12.1): 0 A320 family, 1 737 family, 2 A380, 3 four engine
// heavies, 4 twin engine heavies, 5 regional airliners, 6 swept wing business jets, 7 straight wing business jets,
// 8 turboprop airliners, 9 small twins, 10 helicopters, 11 single engine, -1 in no list. Prefix match, so a family
// needs one entry; full codes where a short prefix would catch other kinds (C17 is a jet transport, GA8 a single prop).
inline int pb_hand_class(const std::string &t) {
  auto is = [&](std::initializer_list<const char *> ps) {
    for (auto p : ps) if (t.rfind(p, 0) == 0) return true;
    return false;
  };
  if (is({"A318", "A319", "A320", "A321", "A19N", "A20N", "A21N"})) return 0;
  if (is({"B731", "B732", "B733", "B734", "B735", "B736", "B737", "B738", "B739", "B37M", "B38M", "B39M", "B3XM"})) return 1;
  if (is({"A388"})) return 2;
  if (t == "C17" || is({"B74", "A34", "A124", "IL76", "IL96", "B52", "C5M", "C130", "A400", "K35R", "E3TF"})) return 3;
  if (is({"A30", "A310", "A33", "A35", "B75", "B76", "B77", "B78", "MD11", "DC10", "A3ST", "A332", "KC2"})) return 4;
  if (is({"E170", "E175", "E190", "E195", "E75L", "E75S", "E290", "E295", "BCS1", "BCS3", "F100", "F70", "B712", "RJ70",
          "RJ85", "RJ1H", "SU95", "MD8", "MD90", "B721", "B722"})) return 5;
  if (is({"CRJ", "CL30", "CL35", "CL60", "GLEX", "GL5T", "GL7T", "GLF", "GA5C", "GA6C", "GA7C", "GA8C", "G150", "G280",
          "FA10", "FA20", "FA50", "FA5X", "FA6X", "FA7X", "FA8X", "F2TH", "F900", "E35L", "E545", "E550", "E55P", "LJ",
          "C680", "C68A", "C700", "C750", "H25", "HDJT", "PC24"})) return 6;
  if (is({"C500", "C501", "C510", "C525", "C526", "C25A", "C25B", "C25C", "C25M", "C550", "C551", "C55B", "C560", "C56X",
          "C650", "BE40", "PRM1", "E50P", "SF50", "EA50"})) return 7;
  if (is({"AT43", "AT44", "AT45", "AT46", "AT72", "AT73", "AT75", "AT76", "DH8", "SF34", "SB20", "D328", "JS31", "JS32",
          "JS41", "F27", "F50", "SW4", "B190", "CL2T", "DHC7"})) return 8;
  if (is({"BE10", "BE20", "BE30", "BE50", "BE55", "BE56", "BE58", "BE60", "BE76", "BE95", "BE99", "BE9L", "BE9T", "B350",
          "PA23", "PA30", "PA31", "PA34", "PA44", "PA60", "P68", "DA42", "DA62", "C303", "C310", "C320", "C335", "C340",
          "C402", "C404", "C411", "C414", "C421", "C425", "C441", "DHC6", "PC6T"})) return 9;
  if (is({"EC20", "EC25", "EC30", "EC35", "EC45", "EC55", "EC75", "H120", "H125", "H130", "H135", "H145", "H155", "H160",
          "H175", "H500", "AS32", "AS3B", "AS50", "AS55", "AS65", "A109", "A119", "A129", "A139", "A149", "A169", "A189",
          "B06", "B407", "B412", "B427", "B429", "B430", "R22", "R44", "R66", "S76", "S92", "BK17", "NH90", "EXPL", "MD52",
          "MD60", "G2CA", "CABR", "UH1"})) return 10;
  if (is({"C150", "C152", "C162", "C170", "C172", "C175", "C177", "C180", "C182", "C185", "C195", "C205", "C206", "C207",
          "C208", "C210", "C72R", "C77R", "P210", "PA18", "PA22", "PA24", "PA25", "PA28", "PA32", "PA38", "PA46", "P28",
          "P32", "P46", "DA20", "DA40", "DA50", "SR20", "SR22", "S22T", "M20", "BE23", "BE24", "BE33", "BE35", "BE36",
          "PC6", "PC7", "PC9", "PC12", "PC21", "TBM", "DR40", "DV20", "AAT3", "TB10", "TB20", "TB21", "RV", "G115",
          "GA8"})) return 11;
  return -1;
}

// Broad kinds, to compare the table with the hand lists: 1 jet, 2 propeller (gliders too), 3 rotor, 4 balloon, 0 none
inline int pb_broad_of_kind(int k) {
  return (k >= 6 && k <= 9) ? 1 : (k == 1 || k == 2 || k == 3 || k == 10) ? 2 : (k == 4 || k == 5) ? 3 : k == 11 ? 4 : 0;
}
inline int pb_broad_of_hand(int c) { return c < 0 ? 0 : c <= 7 ? 1 : c == 10 ? 3 : 2; }

// The generic picture of a table kind (typeclass.h, 1 to 11)
inline int pb_pic_of_kind(int k) {
  switch (k) {
    case 1: return PB_PIC_CESSNA;
    case 2: return PB_PIC_TWIN_SMALL;
    case 3: return PB_PIC_TWIN_LARGE;
    case 4: case 5: return PB_PIC_HELICOPTER;
    case 6: return PB_PIC_JET_NONSWEPT;
    case 7: return PB_PIC_AIRLINER;
    case 8: return PB_PIC_HEAVY_2E;
    case 9: return PB_PIC_HEAVY_4E;
    case 10: return PB_PIC_GLIDER;
    case 11: return PB_PIC_BALLOON;
    default: return PB_PIC_NONE;
  }
}

// The picture of an ADS-B emitter category, for a plane whose type is unknown. Meanings as tar1090 lists them
// (aircraftCategories in github.com/wiedehopf/tar1090/blob/master/html/formatter.js; readsb passes the field on,
// github.com/wiedehopf/readsb/blob/dev/README-json.md): A1 light, A2 small, A3 large, A4 high vortex large (B757),
// A5 heavy, A6 high performance, A7 rotorcraft, B1 glider, B2 lighter than air, B4 ultralight, B6 drone. A2 and A6
// get the light jet picture (tar1090 draws them swept and as a fighter, pictures this board does not have). The rest
// (A0, B0, B3 parachutist, B6 drone, B7 space, C ground) says nothing a picture could show.
inline int pb_pic_of_category(const std::string &c) {
  if (c == "A1" || c == "B4") return PB_PIC_CESSNA;
  if (c == "A2" || c == "A6") return PB_PIC_JET_NONSWEPT;
  if (c == "A3" || c == "A4") return PB_PIC_AIRLINER;
  if (c == "A5") return PB_PIC_HEAVY_2E;
  if (c == "A7") return PB_PIC_HELICOPTER;
  if (c == "B1") return PB_PIC_GLIDER;
  if (c == "B2") return PB_PIC_BALLOON;
  return PB_PIC_NONE;
}

// The picture of a plane: type code ("" or "-" when it sends none) and emitter category ("" when it sends none).
inline int pb_pic(const std::string &type, const std::string &cat) {
  const int k = pb_type_kind(type);
  const int h = pb_hand_class(type);
  if (k != 0) return (h >= 0 && pb_broad_of_hand(h) == pb_broad_of_kind(k)) ? h : pb_pic_of_kind(k);
  if (h >= 0) return h;
  return pb_pic_of_category(cat);
}

// The radar mark of a picture: propeller planes and gliders the cross, helicopters, gyrocopters and balloons the
// round helicopter mark (a balloon is no plane), jets and the unknown the triangle
inline int pb_mark_of_pic(int pic) {
  if (pic == PB_PIC_TWIN_LARGE || pic == PB_PIC_TWIN_SMALL || pic == PB_PIC_CESSNA || pic == PB_PIC_GLIDER) return PB_MARK_PROP;
  if (pic == PB_PIC_HELICOPTER || pic == PB_PIC_BALLOON) return PB_MARK_HELI;
  return PB_MARK_JET;
}
