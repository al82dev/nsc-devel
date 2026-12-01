#include "calls.h"

CallShape::CallShape(int base) : base_(base) {}
CallShape::CallShape(CallPair seed) : base_(static_cast<int>(seed.a + seed.b)) {}
CallPoint CallShape::point() const { return CallPoint{base_, base_ * 2}; }
CallPair CallShape::pair(double scale) const { return CallPair{base_ * scale, base_ + scale}; }
CallMixed CallShape::mixed() const { return CallMixed{base_, base_ * 0.5}; }
CallBig CallShape::big() const { return CallBig{base_, base_ + 1, base_ + 2}; }
CallPoint CallShape::shifted(CallPoint by) const { return CallPoint{base_ + by.x, base_ + by.y}; }
CallBig CallShape::grown(CallBig value, int by) const
{
    return CallBig{value.a + by + base_, value.b + by, value.c + by};
}
CallPair CallShape::withDefault(CallPair value, double k) const { return CallPair{value.a + k + base_, value.b + k}; }
CallMoney CallShape::money() const { return CallMoney(base_ * 100L); }
CallPoint CallShape::origin(int k) { return CallPoint{k, -k}; }
CallPair CallShape::swapped(CallPair value) { return CallPair{value.b, value.a}; }

CallBase::~CallBase() {}
CallPair CallBase::scale(CallPair value, double k) const { return CallPair{value.a * k, value.b * k}; }
CallPoint CallBase::basePoint(CallPoint value) const { return CallPoint{value.x * 10, value.y * 10}; }

CallDerived::CallDerived() : seed{0, 0} {}
CallDerived::CallDerived(CallPair s) : seed(s) {}
CallPair CallDerived::scale(CallPair value, double k) const
{
    return CallPair{value.a * k + seed.a, value.b * k + seed.b};
}
