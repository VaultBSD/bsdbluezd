PORTNAME=	bsdbluezd
DISTVERSION=	0.0.1
CATEGORIES=	comms
.if defined(BSDBLUEZD_LOCAL_TARBALL)
MASTER_SITES=	file://${BSDBLUEZD_LOCAL_TARBALL:H}/
DISTFILES=	${BSDBLUEZD_LOCAL_TARBALL:T}
.endif

MAINTAINER=	skynet.vasyl@gmail.com
COMMENT=	FreeBSD BlueZ-compatible org.bluez D-Bus daemon
WWW=		https://github.com/VaultBSD/bsdbluezd

LICENSE=	BSD3CLAUSE
LICENSE_FILE=	${WRKSRC}/LICENSE

BUILD_DEPENDS=	cli11>0:devel/cli11
LIB_DEPENDS=	libdbus-1.so:devel/dbus

USES=		compiler:c++23-lang meson pkgconfig
USE_RC_SUBR=	bsdbluezd
.if !defined(BSDBLUEZD_LOCAL_TARBALL)
USE_GITHUB=	yes
GH_ACCOUNT=	VaultBSD
GH_PROJECT=	bsdbluezd
GH_TAGNAME=	v${DISTVERSION}
.endif

MESON_ARGS=	-Dtests=false

post-install:
	@${STRIP_CMD} ${STAGEDIR}${PREFIX}/sbin/bsdbluezd
	@${MKDIR} ${STAGEDIR}/var/db/bsdbluezd

.include <bsd.port.mk>
