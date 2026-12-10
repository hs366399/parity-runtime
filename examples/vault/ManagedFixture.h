#ifndef PARITY_EXAMPLES_VAULT_MANAGED_FIXTURE_H
#define PARITY_EXAMPLES_VAULT_MANAGED_FIXTURE_H

#include "Repository.h"

namespace Parity::Vault
{
    void RunManagedFixture(Repository repository, ResourceLease source, ResourceLease destination,
                           std::string_view interruption = {});
}

#endif
