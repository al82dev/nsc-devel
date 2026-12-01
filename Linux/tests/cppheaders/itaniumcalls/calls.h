// A C++ library whose methods take and return trivially copyable records by value. Under the Itanium C++ ABI such a
// record follows the System V C rules: a small one travels in registers, a larger one in memory, and a record
// result returned in memory has its hidden pointer before `this`. Constructors return nothing.
#ifndef CALLS_H
#define CALLS_H

struct CallPoint { int x; int y; };
struct CallPair { double a; double b; };
struct CallMixed { long tag; double value; };
struct CallBig { long a; long b; long c; };

// A trivially copyable class with a constructor and private data, returned in a register.
class CallMoney
{
public:
    explicit CallMoney(long cents) : cents_(cents) {}
    long cents() const { return cents_; }
private:
    long cents_;
};

class CallShape
{
public:
    explicit CallShape(int base);
    explicit CallShape(CallPair seed);
    CallPoint point() const;
    CallPair pair(double scale) const;
    CallMixed mixed() const;
    CallBig big() const;
    CallPoint shifted(CallPoint by) const;
    CallBig grown(CallBig value, int by) const;
    CallPair withDefault(CallPair value, double k = 0.5) const;
    CallMoney money() const;
    static CallPoint origin(int k);
    static CallPair swapped(CallPair value);
    int base() const { return base_; }
    CallPoint inlinePoint() const { return CallPoint{base_, base_ + 1}; }
private:
    int base_;
};

class CallBase
{
public:
    virtual ~CallBase();
    virtual CallPair scale(CallPair value, double k) const;
    CallPoint basePoint(CallPoint value) const;
};

class CallDerived : public CallBase
{
public:
    CallDerived();
    explicit CallDerived(CallPair seed);
    CallPair scale(CallPair value, double k) const override;
    CallPair seed;
};

#endif
