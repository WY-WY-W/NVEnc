Name:       $PACKAGE_NAME$
Version:    $PACKAGE_VERSION$
Release:    1
Group:      Applications
Summary:    $PACKAGE_NAME$
Packager:   $PACKAGE_MAINTAINER$
License:    $PACKAGE_LICENSE$
Source:     tmp.tar.gz
BuildRoot:  %{_tmppath}/%{name}-%{version}-buildroot
BuildArch:  $PACKAGE_ARCH$
Requires:   $PACKAGE_DEPENDS$
Requires:   libnvidia-ngx.so.1()(64bit)

%description
$PACKAGE_DESCRIPTION$

%global debug_package %{nil}
# Keep the proprietary runtime binaries unchanged and private to NVEncC.
%global __strip /bin/true
%global __brp_check_rpaths %{nil}
%global __provides_exclude_from ^/usr/lib/nvencc/.*$
%global __requires_exclude ^lib(nvrtc|nvidia-ngx-vsr)

%prep
rm -rf $RPM_BUILD_ROOT
 
%setup -n %{name}

%build

%install
mkdir -p $RPM_BUILD_ROOT/usr/bin/
cp -a usr/. $RPM_BUILD_ROOT/usr/

%clean
rm -rf $RPM_BUILD_ROOT

%files
%defattr(-, root, root)
/usr/bin/$PACKAGE_BIN$
/usr/lib/nvencc
%license /usr/share/licenses/nvencc/vsr

%changelog
