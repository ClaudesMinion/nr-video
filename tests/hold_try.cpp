// hold_try <pid> <delay ms> <seconds>: holds one program's sound, without any video. For testing by hand.
#include "../src/engine/audio.hpp"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>
int main(int c, char** v) {
    if (c < 4) return 2;
    nrv::AudioHold h;
    h.follow(std::atoi(v[1]));
    h.aim(std::atof(v[2]) / 1000);
    for (int k = 0; k < std::atoi(v[3]); ++k) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        std::printf("held %d, delay now %.2f ms\n", h.streams(), h.now() * 1000);
        std::fflush(stdout);
    }
}
