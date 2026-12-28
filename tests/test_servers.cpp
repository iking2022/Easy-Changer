#ifdef NDEBUG
#undef NDEBUG
#endif
#include "catalog/servers.h"

#include <cassert>
#include <iostream>
#include <vector>

using namespace ServerPicker;

struct FakeSteam : Backend {
    Report report;
    int writes = 0;
    bool ignore = false;
    bool refuse = false;

    Report Read(bool) override { return report; }
    bool Set(const std::vector<std::string>& codes) override {
        ++writes;
        if (refuse) return false;
        if (!ignore) report.active = codes;
        return true;
    }
};

int main() {
    using List = std::vector<std::string>;

    FakeSteam steam;
    steam.report.ready = true;
    steam.report.nodes = {
        {"fra","EU","Франкфурт",55}, {"ord","NA","Чикаго",12},
        {"sto2","EU","Стокгольм · Бромма",29}, {"waw","EU","Варшава",-2}
    };
    Controller selector;
    selector.Refresh(steam, true);
    assert(steam.writes == 0 && selector.choice == "auto" && steam.report.active.empty());

    // Selecting a whole region activates ALL non-failed datacenters in that region, not just the lowest ping.
    assert(selector.Choose(steam, "EU") && steam.report.active == (List{"fra", "sto2", "waw"}));
    assert(selector.choice == "EU");

    // Selecting a single server activates only that server.
    assert(selector.Choose(steam, "fra") && steam.report.active == (List{"fra"}));
    assert(!selector.Choose(steam, "lhr") && steam.report.active == (List{"fra"}));
    assert(!selector.Choose(steam, "NA;quit") && steam.writes == 2);

    // Failed or ignored backend writes keep previous selection and surface an error.
    steam.ignore = true;
    assert(!selector.Choose(steam, "NA") && !selector.error.empty() && selector.choice == "fra");
    assert(steam.report.active == (List{"fra"}));
    steam.ignore = false;
    steam.refuse = true;
    assert(!selector.Choose(steam, "NA") && selector.choice == "fra");
    steam.refuse = false;

    // Auto clears the active server pool.
    assert(selector.Choose(steam, "auto") && steam.report.active.empty());

    // Region / single server cannot be applied when zero selected servers have a valid ping.
    steam.report.nodes[0].ping = -1;
    steam.report.nodes[2].ping = -2;
    assert(!selector.Choose(steam, "EU") && steam.report.active.empty());
    assert(!selector.Choose(steam, "fra") && steam.report.active.empty());

    // Delayed startup restore waits while selected servers are still measuring (-2), then applies ALL of them.
    Controller saved;
    saved.Restore("EU");
    saved.Refresh(steam, true);
    assert(saved.pending && steam.report.active.empty());
    steam.report.nodes[0].ping = 42;
    saved.Refresh(steam, false);
    assert(saved.pending && steam.report.active.empty()); // sto2 and waw still measuring
    steam.report.nodes[2].ping = 18;
    steam.report.nodes[3].ping = 33;
    saved.Refresh(steam, false);
    assert(!saved.pending && steam.report.active == (List{"fra", "sto2", "waw"}));

    // When Steam is unavailable, Choose("auto") resets local choice and warns.
    steam.report.ready = false;
    assert(!saved.Choose(steam, "NA") && !saved.error.empty());
    assert(saved.Choose(steam, "auto") && saved.choice == "auto" && !saved.pending);
    assert(!saved.error.empty());

    steam.report.ready = true;
    steam.report.active.clear();
    steam.report.nodes[3].ping = -2;
    Controller city;
    city.Restore("waw");
    city.Refresh(steam, true);
    assert(city.pending && steam.report.active.empty()); // No ping data yet.
    steam.report.nodes[3].ping = 33;
    city.Refresh(steam, false);
    assert(!city.pending && steam.report.active == (List{"waw"}));

    Controller malformed;
    malformed.Restore("whatever");
    assert(!malformed.pending && malformed.choice == "auto");

    // Hosting-only Deadlock datacenters (dsto, hel, fsn, eat) and multi-server lists are valid.
    assert(Valid("sto,dhel") && Valid("sto2,dhel,ord") && Valid("dsto,hel,fsn,eat"));
    for (const auto* invalid : {",sto", "sto,", "sto,,dhel", "sto,sto", "sto, dhel",
                                "sto,auto", "EU,waw", "sto,zzz", "RU", "auto,EU"}) {
        assert(!Valid(invalid));
        malformed.Restore(invalid);
        assert(!malformed.pending && malformed.choice == "auto");
    }

    // Multi-server pool: ALL selected reachable servers become active simultaneously!
    FakeSteam network;
    network.report.ready = true;
    network.report.nodes = {
        {"fra","EU","Франкфурт",1}, {"sto2","EU","Стокгольм · Бромма",47},
        {"dhel","EU","Хельсинки · 2",32}, {"hel","EU","Хельсинки",28},
        {"dsto","EU","Стокгольм · 3",35}, {"ord","NA","Чикаго",100}
    };
    Controller pool;
    assert(pool.Choose(network, "sto2,dhel,dsto,hel") && pool.choice == "sto2,dhel,dsto,hel");
    assert(network.report.active == (List{"sto2", "dhel", "dsto", "hel"}) && network.writes == 1);

    // Ping fluctuations do not rewrite or drop servers from the active pool.
    network.report.nodes[1].ping = 20;
    pool.Refresh(network, true);
    assert(network.report.active == (List{"sto2", "dhel", "dsto", "hel"}) && network.writes == 1);

    // Cross-region multi-server selection keeps EVERY selected server active simultaneously.
    assert(pool.Choose(network, "dhel,ord") && network.report.active == (List{"dhel", "ord"}));

    // Dead server (-1) is omitted while remaining selected servers stay active.
    network.report.nodes[2].ping = -1;
    assert(pool.Choose(network, "dhel,ord") && network.report.active == (List{"ord"}));

    // When zero selected servers have valid pings (-1 and -2), Choose fails and keeps prior state.
    network.report.nodes[5].ping = -2;
    assert(!pool.Choose(network, "ord,dhel") && pool.choice == "dhel,ord");
    assert(!pool.Choose(network, "lhr,waw") && network.report.active == (List{"ord"}));
    assert(!pool.Choose(network, "ord,invalid") && network.writes == 3);

    // Reset back to Auto.
    assert(pool.Choose(network, "auto") && network.report.active.empty());

    // Startup restore with a multi-server list waits for measuring nodes, then activates ALL of them.
    network.report.nodes[1].ping = 45;
    network.report.nodes[2].ping = -2;
    pool.Restore("sto2,dhel");
    pool.Refresh(network, true);
    assert(pool.pending && network.report.active.empty());
    network.report.nodes[2].ping = 22;
    pool.Refresh(network, false);
    assert(!pool.pending && network.report.active == (List{"sto2", "dhel"}) && pool.choice == "sto2,dhel");

    // Final poll applies the pool as long as at least one selected server responded.
    network.report.active.clear();
    network.report.nodes[2].ping = -2;
    pool.Restore("sto2,dhel");
    pool.Refresh(network, false, true);
    assert(!pool.pending && network.report.active == (List{"sto2", "dhel"}));

    // One saved server missing from this session: available selected servers still apply.
    assert(pool.Choose(network, "waw,sto2,hel"));
    assert(pool.choice == "waw,sto2,hel" && network.report.active == (List{"sto2", "hel"}));

    // Refused backend write keeps previous multi-server pool intact.
    network.refuse = true;
    assert(!pool.Choose(network, "fra,sto2") && pool.choice == "waw,sto2,hel");
    assert(network.report.active == (List{"sto2", "hel"}));

    std::cout << "PASS multi-server pools, regions, hosting-only POPs, reset, delayed restore and rollback\n";
}
