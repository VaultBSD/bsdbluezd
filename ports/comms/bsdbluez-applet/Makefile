PORTNAME=	bsdbluez-applet
DISTVERSION=	0.0.1
CATEGORIES=	comms
.if defined(BSDBLUEZD_LOCAL_TARBALL)
MASTER_SITES=	file://${BSDBLUEZD_LOCAL_TARBALL:H}/
DISTFILES=	${BSDBLUEZD_LOCAL_TARBALL:T}
.endif

MAINTAINER=	skynet.vasyl@gmail.com
COMMENT=	Qt6 Bluetooth GUI & tray applet for Noctalia and KDE Plasma
WWW=		https://github.com/VaultBSD/bsdbluezd

LICENSE=	BSD3CLAUSE
LICENSE_FILE=	${WRKSRC}/LICENSE

BUILD_DEPENDS=	cli11>0:devel/cli11
RUN_DEPENDS=	bsdbluezd>=${DISTVERSION}:comms/bsdbluezd

USES=		compiler:c++23-lang desktop-file-utils meson pkgconfig python:build qt:6
USE_QT=		base
.if !defined(BSDBLUEZD_LOCAL_TARBALL)
USE_GITHUB=	yes
GH_ACCOUNT=	VaultBSD
GH_PROJECT=	bsdbluezd
GH_TAGNAME=	v${DISTVERSION}
.endif

WRKSRC=		${WRKDIR}/bsdbluezd-${DISTVERSION}
MESON_ARGS=	-Dbuild_dbus_daemon=false -Dapplet=true -Dtests=false

PLIST_FILES=	bin/bsdbluez-applet \
		etc/xdg/autostart/bsdbluez-applet-autostart.desktop \
		share/applications/bsdbluez-applet.desktop \
		share/man/man1/bsdbluez-applet.1.gz

post-install:
	@${STRIP_CMD} ${STAGEDIR}${PREFIX}/bin/bsdbluez-applet

.include <bsd.port.mk>
