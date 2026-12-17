#include <catch2/catch_test_macros.hpp>

#include "dmabuf.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

TEST_CASE( "dmabuf_attributes_copy duplicates FDs with CLOEXEC and finish closes them", "[dmabuf]" )
{
	int fds[2] = { -1, -1 };
	REQUIRE( pipe2( fds, O_CLOEXEC ) == 0 );

	dmabuf_attributes src{};
	src.width = 1920;
	src.height = 1080;
	src.format = DRM_FORMAT_XRGB8888;
	src.modifier = 0x1234;
	src.n_planes = 2;
	src.offset[0] = 0;
	src.offset[1] = 4096;
	src.stride[0] = 7680;
	src.stride[1] = 3840;
	src.fd[0] = fds[0];
	src.fd[1] = fds[1];

	dmabuf_attributes dst{};
	REQUIRE( dmabuf_attributes_copy( &dst, &src ) );
	CHECK( dst.width == 1920 );
	CHECK( dst.height == 1080 );
	CHECK( dst.format == DRM_FORMAT_XRGB8888 );
	CHECK( dst.modifier == 0x1234 );
	CHECK( dst.n_planes == 2 );
	CHECK( dst.offset[1] == 4096 );
	CHECK( dst.stride[0] == 7680 );
	CHECK( dst.fd[0] != src.fd[0] );
	CHECK( dst.fd[1] != src.fd[1] );
	CHECK( ( fcntl( dst.fd[0], F_GETFD ) & FD_CLOEXEC ) != 0 );
	CHECK( ( fcntl( dst.fd[1], F_GETFD ) & FD_CLOEXEC ) != 0 );

	dmabuf_attributes_finish( &dst );
	CHECK( dst.n_planes == 0 );
	CHECK( dst.fd[0] == -1 );
	CHECK( dst.fd[1] == -1 );

	// Original descriptors remain open until closed by src owner
	CHECK( fcntl( src.fd[0], F_GETFD ) >= 0 );
	CHECK( fcntl( src.fd[1], F_GETFD ) >= 0 );
	dmabuf_attributes_finish( &src );
	CHECK( src.n_planes == 0 );
}

TEST_CASE( "dmabuf_attributes_copy cleans up partial dupes on failure", "[dmabuf]" )
{
	int fds[2] = { -1, -1 };
	REQUIRE( pipe2( fds, O_CLOEXEC ) == 0 );
	close( fds[1] );

	dmabuf_attributes src{};
	src.n_planes = 2;
	src.fd[0] = fds[0];
	src.fd[1] = -1;

	dmabuf_attributes dst{};
	CHECK_FALSE( dmabuf_attributes_copy( &dst, &src ) );
	CHECK( dst.n_planes == 0 );
	CHECK( dst.fd[0] == -1 );
	CHECK( dst.fd[1] == -1 );

	close( fds[0] );
}
