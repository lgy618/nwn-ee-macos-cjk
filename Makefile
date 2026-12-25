DYLIB = nwn_cht.dylib
CXXFLAGS = -std=c++17 -O2 -Itools

all: $(DYLIB)

$(DYLIB): src/nwn_cht.cpp tools/cjk_cps.h
	$(CXX) $(CXXFLAGS) -dynamiclib -arch arm64 src/nwn_cht.cpp -o $@

clean:
	rm -f $(DYLIB)

.PHONY: all clean
