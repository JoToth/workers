// Reuse the qualified inert owner contract unchanged; add distinct
// result-reporting cases to the actual installed application. No workload.
#define main prior_owner_application_contract_main
#include "../native_cgroup_owner_application/contract.cpp"
#undef main
int main(int argc, char** argv) {
  const int prior = prior_owner_application_contract_main(argc, argv);
  if (prior) return prior;
  try {
    for (const auto& test : std::vector<std::pair<OwnerLaunchResult, std::string>>{
          {{OwnerLaunchStatus::failed, EIO}, "failed"},
          {{OwnerLaunchStatus::indeterminate, ETIMEDOUT}, "indeterminate"}}) {
      const auto observation = run(argv[2], false, test.first);
      describe(test.second.c_str(), observation);
      check(observation.calls == 1 && observation.result.status == test.first.status &&
            observation.result.error == test.first.error && observation.exit == 1 &&
            observation.out.empty() && observation.err == "Secure Sandbox: owner launch status=" +
                test.second + " errno=" + std::to_string(test.first.error) + "\n", "owner result contract");
    }
    std::cout << "PASS: application owner result controls 4/4 (inert operation)\n";
    return 0;
  } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 9; }
}
