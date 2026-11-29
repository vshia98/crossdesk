export const mobileCommand: (json: string) => void;
export const mobilePoll: () => string;
export const mobileGenerateTrustKey: () => string;
export const mobileTrustInfo: (seed: string, deviceId: string) => string;
export const mobileDirectEndpoint: (target: string, domainOnly?: boolean) => string;
export const mobileAllowedHost: (host: string) => boolean;
export const mobileReleaseListURL: string;
export const mobileCheckRelease: (releases: string, installed: string, local: boolean, request: number) => void;
export const mobileGameLayout: (request: string) => string;
