#include "shape.h"

double Shape::area() const { return 1.5; }

int scale(int value) { return value * 2; }
int scale(int value, int factor) { return value * factor; }