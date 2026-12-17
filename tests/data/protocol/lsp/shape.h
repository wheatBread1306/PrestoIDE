#pragma once
#include <string>
#include <utility>

struct Base {
    virtual ~Base() = default;
    virtual double area() const = 0;
};

struct Shape : Base {
    explicit Shape(std::string name) : name_(std::move(name)) {}
    double area() const override;
    const std::string& name() const { return name_; }

private:
    std::string name_;
};

int scale(int value);
int scale(int value, int factor);