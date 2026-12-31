# QuanuX HiveDB security

QuanuX reviews security reports for the current rolling beta of this component. Include the exact commit or package build and operating system, plus the smallest reproduction possible using synthetic data. Describe the observed impact and the expected behavior.

Use the **Security** tab and **Report a vulnerability** for a private disclosure. Please keep credentials, production data, proprietary trading records and exploit details out of public discussions. If private reporting is unavailable, contact QuanuX through https://quanux.org and ask for a confidential reporting channel before sharing details.

QuanuX maintains this software internally. Security reports are welcome. We do not accept outside patches or pull requests.

## Review process

The **HiveDB security and quality** workflow uses a manual CodeQL build for C/C++, the security-and-quality query suite and a native package check. The QuanuX release queue runs one repository at a time. Inspect the completed Actions run, its commit and code scanning results before drawing conclusions. A source digest establishes content identity. It does not establish authorization, exploit resistance or suitability for live trading.
