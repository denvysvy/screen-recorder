#pragma once
#include "profile.hpp"
#include <stdexcept>
#include <cstdio>

// Retry only at startup. Never splice a new stream into a recording in flight.
template<class Open>
auto open_mode(Conversion requested, Open open) {
    try {
        return open(requested);
    } catch (const std::runtime_error& error) {
        if (requested!=Conversion::gpu && requested!=Conversion::bgra) throw;
        std::fprintf(stderr,"Requested %s unavailable: %s. Retrying cpu.\n",
                     mode_name(requested),error.what());
    }
    return open(Conversion::cpu);
}
