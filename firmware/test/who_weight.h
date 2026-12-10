// WHO weight-for-age reference, shared by babyband_test.cpp and the
// documentation figures (dynweigh_plotdata.cpp).
#pragma once

// WHO weight-for-age, boys and girls, P3 / P50 / P97 in kg. Boys' P97 and girls'
// P3 are the outer edges a real baby can sit on.
struct Row { double mo, bP3, bP50, bP97, gP3, gP50, gP97; };
static const Row WHO[] = {
  { 0,  2.5, 3.3,  4.4,  2.4, 3.2,  4.2},
  { 1,  3.4, 4.5,  5.8,  3.2, 4.2,  5.5},
  { 2,  4.3, 5.6,  7.1,  3.9, 5.1,  6.6},
  { 3,  5.0, 6.4,  8.0,  4.5, 5.8,  7.5},
  { 4,  5.6, 7.0,  8.7,  5.0, 6.4,  8.2},
  { 6,  6.4, 7.9,  9.8,  5.7, 7.3,  9.3},
  { 9,  7.1, 8.9, 11.0,  6.5, 8.2, 10.5},
  {12,  7.7, 9.6, 12.0,  7.0, 8.9, 11.5},
  {18,  8.8,10.9, 13.7,  8.1,10.2, 13.2},
  {24,  9.7,12.2, 15.3,  9.0,11.5, 14.8},
};
static const int NWHO = (int)(sizeof(WHO) / sizeof(WHO[0]));
