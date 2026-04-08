# BSAFE

Windows backup and recovery: CLI agent, local service, optional GUI, and optional management server.

## Documentation

All documentation is under **docs/**:

- **[Documentation home](docs/README.html)** – user guides, developer docs, and operations.
- **[Customer launch checklist](docs/operations/CUSTOMER_LAUNCH_CHECKLIST.md)** – portal go-live, product release gates, and commercial readiness before selling.
- **User:** [User docs index](docs/user/index.html) – getting started, Agent/Manager reference, licensing, troubleshooting.
- **Developer:** [Developer docs index](docs/developer/index.html) – architecture, protocols, deployment, [config reference](docs/developer/CONFIG_REFERENCE.md), [error handling](docs/developer/ERROR_HANDLING.md), [codebase audit](docs/developer/CODEBASE_AUDIT.md).

## Build

Open **BSAFE.sln** in Visual Studio (C++ and C# projects). The installer (WiX) and GUI (WPF) are in the solution. Product version is set in **Directory.Build.props** at the repo root.

## License

See [docs/legal/LICENSE.txt](docs/legal/LICENSE.txt).
