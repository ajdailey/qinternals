#pragma once

#include "qi/enrich/file_facts.h"
#include "qi/native/signatures.h"
#include "qi/native/values.h"

namespace qi::enrich {

// The verdict over what Windows reported of a signature in a check under `mode`. Only code 0, or a
// code that says the revocation status is missing, can lead to a verified verdict, and then only
// when the certificate chains report nothing but a missing revocation status: the code depends on
// the user's policy settings. Any other code is kNotTrusted with that code.
[[nodiscard]] Signature Judge(const native::SignatureFacts& facts, native::RevocationMode mode);

// Whether the verdict can be kept for the life of the process. Not one that can differ once a
// server answers (an online check with the revocation status unknown, an issuer certificate missing
// or a root not trusted), and not one of a check that can have failed itself (TrustProblem::kOther)
// or of a file that could not be read, changed or was not checked.
[[nodiscard]] bool CanKeep(const Signature& signature) noexcept;

}  // namespace qi::enrich
