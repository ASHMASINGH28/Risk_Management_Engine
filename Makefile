CXX      := g++
CXXFLAGS := -std=c++20 -O3 -march=native -Wall -Wextra -Iinclude
LDFLAGS  := -pthread

SRC := src/main.cpp
BIN := risk_engine_demo

.PHONY: all run clean

all: $(BIN)

$(BIN): $(SRC) include/risk_engine/*.hpp
	$(CXX) $(CXXFLAGS) $(SRC) -o $(BIN) $(LDFLAGS)

run: $(BIN)
	./$(BIN)

clean:
	rm -f $(BIN)
