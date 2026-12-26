/** Signals that the current credential was rejected and the work should wait for authorization. */
export class OAuthAuthorizationRequired extends Error {
	constructor() {
		super("OAuth authorization required");
		this.name = "OAuthAuthorizationRequired";
	}
}
