#pragma once

#include "mcp2515_driver.h"

#include <cstdint>

namespace Can
{
    struct HealthClassification
    {
        bool spiValid = false;
        bool overflow = false;
        bool errorWarning = false;
        bool errorPassive = false;
        bool busOff = false;
        bool modeMismatch = false;
        bool configurationMismatch = false;
        bool requiresRecovery = false;
    };

    inline bool healthIsFilledWith(
        const Mcp2515Health& health,
        std::uint8_t value)
    {
        return health.canstat == value && health.canctrl == value &&
               health.tec == value && health.rec == value &&
               health.cnf1 == value && health.cnf2 == value &&
               health.cnf3 == value && health.caninte == value &&
               health.canintf == value && health.eflg == value &&
               health.rxb0ctrl == value && health.rxb1ctrl == value;
    }

    inline HealthClassification classifyHealth(
        const Mcp2515Health& health,
        const Mcp2515InitReport& report)
    {
        HealthClassification result;
        const bool allOnes = healthIsFilledWith(health,0xFF);
        const bool allZero = healthIsFilledWith(health,0x00);
        result.spiValid = !allOnes && !allZero;
        if (!result.spiValid)
        {
            result.requiresRecovery = true;
            return result;
        }

        result.overflow = (health.eflg & 0xC0U) != 0U;
        result.errorWarning = (health.eflg & 0x07U) != 0U;
        result.errorPassive = (health.eflg & 0x18U) != 0U;
        result.busOff = (health.eflg & 0x20U) != 0U;
        result.modeMismatch =
            (health.canstat & 0xE0U) != report.expectedMode ||
            (health.canctrl & 0xE0U) != report.expectedMode;
        result.configurationMismatch =
            health.cnf1 != report.expectedCnf1 ||
            health.cnf2 != report.expectedCnf2 ||
            health.cnf3 != report.expectedCnf3 ||
            health.caninte != 0x23 ||
            (health.rxb0ctrl & 0x64U) != 0x04U ||
            (health.rxb1ctrl & 0x60U) != 0x00U;
        result.requiresRecovery =
            result.modeMismatch || result.configurationMismatch;
        return result;
    }

    inline bool requiresConfirmedRecovery(
        const Mcp2515Health& first,
        const Mcp2515Health& confirmation,
        const Mcp2515InitReport& report)
    {
        return classifyHealth(first,report).requiresRecovery &&
               classifyHealth(confirmation,report).requiresRecovery;
    }
}
