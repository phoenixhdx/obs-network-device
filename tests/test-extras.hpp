#pragma once

// Tests that need Qt (persistence, ONVIF imaging parsers) or the panorama code.
// Returns the number of failed checks.
int runExtraTests(bool verbose);
