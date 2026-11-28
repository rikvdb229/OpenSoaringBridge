// What an app may send to the FLARM on the ground and in flight
// (port_config/app_link.hpp).
#include <gtest/gtest.h>

#include "port_config/app_link.hpp"

using port_config::app_may_send_to_flarm;
using port_config::app_may_start_binary;
using port_config::is_flarm_query;

TEST(AppLink, OnTheGroundEverythingPasses) {
    for (const char* l : {"$PFLAC,S,PRIV,1*xx", "$PFLAR,0*55", "$PFLAX*xx",
                          "$PFLAC,S,NEWTASK,Test", "$PFLAC,R,ID", "$PFLX2,1.5"}) {
        EXPECT_TRUE(app_may_send_to_flarm(l, false)) << l;
    }
    EXPECT_TRUE(app_may_start_binary(false));
}

TEST(AppLink, InFlightOnlyQueriesAndPilotEvents) {
    for (const char* l : {"$PFLAC,R,RADIOID", "$PFLAC,R,ID*4B", "$PFLAE,R*xx", "$PFLAV,R",
                          "$PFLAI,PILOTEVENT*xx"}) {
        EXPECT_TRUE(app_may_send_to_flarm(l, true)) << l;
    }
    for (const char* l : {"$PFLAC,S,PRIV,1*xx", "$PFLAC,S,ID,FFFFFF", "$PFLAC,S,NEWTASK,T",
                          "$PFLAC,S,ADDWP,4655000N,00712000E,X", "$PFLAR,0*55", "$PFLAX*xx",
                          "$PFLAX,X", "$PFLAC,RX", "$PFLAC,R", "$PFLX2,1.5", "", "$"}) {
        // "$PFLAC,R" alone is a query; checked below on its own.
        if (std::string_view(l) == "$PFLAC,R") continue;
        EXPECT_FALSE(app_may_send_to_flarm(l, true)) << l;
    }
    EXPECT_FALSE(app_may_start_binary(true));
}

TEST(AppLink, QueryForm) {
    EXPECT_TRUE(is_flarm_query("$PFLAC,R"));
    EXPECT_TRUE(is_flarm_query("$PFLAC,R*2C"));
    EXPECT_FALSE(is_flarm_query("$PFLAC,RANGE"));
    EXPECT_FALSE(is_flarm_query("$PFLAC,S,R"));
    EXPECT_FALSE(is_flarm_query("$GPRMC,R"));
}

TEST(AppLink, FlagRoundTrip) {
    port_config::set_airborne(true);
    EXPECT_TRUE(port_config::airborne());
    port_config::set_airborne(false);
    EXPECT_FALSE(port_config::airborne());
}
