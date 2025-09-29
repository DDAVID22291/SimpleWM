CXXFLAGS ?= -Wall -g
CXXFLAGS += -std=c++1y
CXXFLAGS += -DGLOG_USE_GLOG_EXPORT
CXXFLAGS += `pkg-config --cflags x11 libglog`
LDFLAGS += `pkg-config --libs x11 libglog`

all: basic_wm

HEADERS = \
    configuration.hpp \
    wm.hpp
SOURCES = \
    configuration.cpp \
    wm.cpp \
    main.cpp
OBJECTS = $(SOURCES:.cpp=.o)

simplewm: $(HEADERS) $(OBJECTS)
	$(CXX) -o $@ $(OBJECTS) $(LDFLAGS)

.PHONY: clean
clean:
	rm -f simplewm $(OBJECTS)

