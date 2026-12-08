#pragma once

#include <cstdio>
#include <exception>
#include <source_location>

struct Tests {
    int checks{};
    int failures{};

    void check(bool ok, const char* message, std::source_location where = std::source_location::current()) {
        ++checks;
        if (ok) return;
        ++failures;
        std::fprintf(stderr, "%s:%u: %s\n", where.file_name(), static_cast<unsigned>(where.line()), message);
    }

    template<class F>
    void section(const char* name, F&& run) {
        try { run(*this); }
        catch (const std::exception& error) {
            ++checks;
            ++failures;
            std::fprintf(stderr, "%s: %s\n", name, error.what());
        } catch (...) { check(false, name); }
    }
};

void run_storage_alert_tests(Tests& tests);
void run_protocol_tests(Tests& tests);
void run_ipc_tests(Tests& tests);
