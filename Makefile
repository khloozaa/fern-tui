CXX      ?= g++
CXXFLAGS ?= -std=c++17 -O2 -Wall -pthread

bin/fern: src/main.cpp
	@mkdir -p bin
	$(CXX) $(CXXFLAGS) src/main.cpp -o bin/fern

run: bin/fern
	./bin/fern

clean:
	rm -rf bin

.PHONY: run clean
